// The values of a column as they lie in the file: page after page, each packed by itself, and most by a
// dictionary that stands before them. https://parquet.apache.org/docs/file-format/data-pages/
import { because } from '../../errors';
import type { Cell } from '../../grid/book';
import type { LookTranslator } from '../../say';
import type { Bytes } from '../../source';
import type { Flat } from './columns';
import { BOOLEAN, type Chunk } from './footer';
import { PLAIN as NOT_PACKED, type Reach } from './reach';
import { numbersIn } from './runs';
import { flag, Thrift, whole } from './thrift';
import { plainOf, type Values } from './values';

/** What stands before a page. It can say its least and its largest value, and these can be long. */
const [HEAD, MOST_HEAD] = [1024, 1024 * 1024];

const [DATA, DICTIONARY, DATA_2] = [0, 2, 3];
const ENCODINGS = [
  ...['PLAIN', '', 'PLAIN_DICTIONARY', 'RLE', 'BIT_PACKED', 'DELTA_BINARY_PACKED'],
  ...['DELTA_LENGTH_BYTE_ARRAY', 'DELTA_BYTE_ARRAY', 'RLE_DICTIONARY', 'BYTE_STREAM_SPLIT'],
];
const [PLAIN, OLD_DICTIONARY, RLE, BY_DICTIONARY] = [0, 2, 3, 8];
const NO_LEVELS = [0, 0] as const;
const notRead = (encoding: number) =>
  because('encoded', { name: ENCODINGS[encoding] ?? `#${encoding}` });

interface Page {
  readonly kind: number;
  /** Of what is behind its head. */
  readonly packed: number;
  readonly size: number;
  readonly count: number;
  readonly encoding: number;
  readonly isPacked: boolean;
  /** How it is written which values are missing. */
  readonly levelsBy: number;
  /** Of the second kind of pages: where that is, which is not packed there, and where the values are. */
  readonly levels: readonly [from: number, to: number];
}

/** Of each kind of page the fields that count. */
const dataIn = (from: Thrift) => from.struct({ 1: whole, 2: whole, 3: whole });
const dictionaryIn = (from: Thrift) => from.struct({ 1: whole, 2: whole });
const secondIn = (from: Thrift) => from.struct({ 1: whole, 4: whole, 5: whole, 6: whole, 7: flag });
/** What is not said is no zero: nobody knows then what is in the page. */
const said = (value = -1): number => {
  if (value < 0) throw because('broken');
  return value;
};

const pageIn = (read: Thrift): Page => {
  const found = read.struct({
    ...{ 1: whole, 2: whole, 3: whole },
    ...{ 5: dataIn, 7: dictionaryIn, 8: secondIn },
  });
  const { 1: kind, 5: data, 7: words, 8: second } = found;
  const [size, packed] = [said(found[2]), said(found[3])];
  const page = { kind: said(kind), size, packed, levelsBy: RLE, levels: NO_LEVELS, isPacked: true };
  if (kind === DATA) {
    const [count, encoding] = [said(data?.[1]), said(data?.[2])];
    return { ...page, count, encoding, levelsBy: said(data?.[3]) };
  }
  if (kind === DICTIONARY) return { ...page, count: said(words?.[1]), encoding: said(words?.[2]) };
  if (kind !== DATA_2) return { ...page, count: 0, encoding: PLAIN };
  // Some write also for a column of one value a row how often it is there: that stands before.
  const others = said(second?.[6]);
  const levels = [others, others + said(second?.[5])] as const;
  if (levels[1] > Math.min(size, packed)) throw because('broken');
  const { 7: isPacked = true } = second ?? {};
  return { ...page, count: said(second?.[1]), encoding: said(second?.[4]), levels, isPacked };
};

const headAt = async (reach: Reach, at: number, left: number) => {
  for (let most = HEAD; ; most *= 8) {
    const read = new Thrift(await reach.take(at, Math.min(most, left)));
    try {
      return { page: pageIn(read), length: read.at };
    } catch (error) {
      // It may go on behind what is there.
      if (most >= left || most >= MOST_HEAD) throw error;
    } finally {
      reach.went(read.at);
    }
  }
};

/** What has its length before it, and what is behind that. */
const apart = (bytes: Bytes): readonly [Bytes, Bytes] => {
  if (bytes.length < 4) throw because('broken');
  const end = 4 + new DataView(bytes.buffer, bytes.byteOffset).getUint32(0, true);
  if (end > bytes.length) throw because('broken');
  return [bytes.subarray(4, end), bytes.subarray(end)];
};

/** Of `count` rows which of the values is theirs, or -1 for one without; and how many values that is. */
const placesIn = (written: Bytes, levels: number, count: number) => {
  const places = new Int32Array(count).fill(-1);
  let there = 0;
  // Less than all of them: something that it stands in is missing already.
  for (const [row, level] of numbersIn(written, 32 - Math.clz32(levels), count).entries()) {
    if (level > levels) throw because('broken');
    if (level !== levels) continue;
    places[row] = there;
    there += 1;
  }
  return { places, there };
};

interface Dictionary {
  readonly values: Values;
  readonly count: number;
}

interface Part {
  /** Its first row. */
  readonly from: number;
  readonly count: number;
  readonly values: Values;
  /** `undefined`: each row has a value. */
  readonly places: Int32Array | undefined;
}

const NONE: Cell = { is: 'none', text: 'NULL' };

/** The first rows of one column. */
export class Strip {
  #rows = 0;
  readonly #parts: Part[] = [];

  constructor(
    private readonly t: LookTranslator,
    private readonly column: Flat,
  ) {}

  /** The first `rows` of the next group, which has `all`. */
  async add(reach: Reach, { from, size, codec }: Chunk, rows: number, all: number): Promise<void> {
    const { t, column } = this;
    const [end, until, last] = [from + size, this.#rows + rows, this.#rows + all];
    let known: Dictionary | undefined;
    for (let at = from; this.#rows < until; ) {
      await reach.turn();
      const { page, length } = await headAt(reach, at, end - at);
      at += length;
      // What is behind its end belongs to another one.
      if (page.packed > end - at) throw because('broken');
      const packed = await reach.take(at, page.packed);
      reach.went(packed.length);
      at += page.packed;
      const { kind, levels } = page;
      if (kind !== DATA && kind !== DATA_2 && kind !== DICTIONARY) continue;
      const bytes = await reach.unpack(
        packed.subarray(levels[1]),
        page.isPacked ? codec : NOT_PACKED,
        page.size - levels[1],
      );
      if (kind === DICTIONARY) {
        if (page.encoding !== PLAIN && page.encoding !== OLD_DICTIONARY) {
          throw notRead(page.encoding);
        }
        known = { values: plainOf(t, bytes, page.count, column), count: page.count };
        continue;
      }
      if (page.count > last - this.#rows) throw because('broken');
      const count = Math.min(page.count, until - this.#rows);
      const part = { from: this.#rows, count };
      this.#rows += count;
      if (column.levels === 0) {
        const values = this.#values(page, bytes, count, known);
        this.#parts.push({ ...part, values, places: undefined });
        continue;
      }
      if (page.levelsBy !== RLE) throw notRead(page.levelsBy);
      const [own, rest] = kind === DATA ? apart(bytes) : [packed.subarray(...levels), bytes];
      const { places, there } = placesIn(own, column.levels, count);
      this.#parts.push({ ...part, places, values: this.#values(page, rest, there, known) });
    }
  }

  /** Those from `from` to before `to`. */
  cells(from: number, to: number): readonly Cell[] {
    const cells: Cell[] = [];
    let nth = this.#parts.findLastIndex((part) => part.from <= from);
    for (let row = from; row < to; row += 1) {
      let part = this.#parts[nth];
      while (part !== undefined && row >= part.from + part.count) {
        nth += 1;
        part = this.#parts[nth];
      }
      if (part === undefined) break;
      const place =
        part.places === undefined ? row - part.from : (part.places[row - part.from] ?? -1);
      cells.push(place < 0 ? NONE : part.values(place));
    }
    return cells;
  }

  /** The first `count` of those in a page. */
  #values({ encoding }: Page, bytes: Bytes, count: number, known: Dictionary | undefined): Values {
    const { t, column } = this;
    if (encoding === PLAIN || count === 0) return plainOf(t, bytes, count, column);
    if (encoding === RLE && column.physical === BOOLEAN) {
      const said = numbersIn(apart(bytes)[0], 1, count);
      return (nth) => ({ text: String(said[nth] === 1) });
    }
    if (encoding !== BY_DICTIONARY && encoding !== OLD_DICTIONARY) throw notRead(encoding);
    const numbers = numbersIn(bytes.subarray(1), bytes[0] ?? 0, count);
    if (known === undefined || numbers.some((number) => number >= known.count)) {
      throw because('broken');
    }
    return (nth) => known.values(numbers[nth] ?? 0);
  }
}
