// The pages of a SQLite file, each read when it is asked for: https://www.sqlite.org/fileformat2.html
// Those that lie near each other come together, and what was written last comes from beside the file.
import { because } from '../errors';
import type { Bytes } from '../source';
import type { Stage } from '../viewer';
import { isBegun } from './journal';
import { isSame, MOST_WAL, type Wal, walOf } from './wal';

/** What another request costs, as bytes that could come in that time: a gap this wide is read too. */
const REQUEST = 64 * 1024;
/** Read to count the rows of a table: a second or two on a good line. It is kept, for those rows. */
export const MOST_COUNTED = 16 * 1024 * 1024;
export const HEAD = 100;
const SIGN = 'SQLite format 3\0';
const ENCODINGS = ['utf-8', 'utf-8', 'utf-16le', 'utf-16be'] as const;
const LEAST_PAGE = 512;
const LARGEST_PAGE = 65_536;
/** SQLite holds each page to it. */
const LEAST_USABLE = 480;
/** In the two bytes that say how the file is written: by way of a second one beside it. */
const BY_WAL = 2;

interface Head {
  readonly size: number;
  readonly usable: number;
  readonly encoding: (typeof ENCODINGS)[number];
  readonly isByWal: boolean;
}

const headOf = (bytes: Bytes): Head => {
  const isOne = [...SIGN].every((sign, at) => bytes[at] === sign.charCodeAt(0));
  if (!isOne || bytes.length < HEAD) throw because('broken');
  const data = new DataView(bytes.buffer, bytes.byteOffset, HEAD);
  const said = data.getUint16(16);
  const size = said === 1 ? LARGEST_PAGE : said;
  const usable = size - data.getUint8(20);
  const encoding = ENCODINGS[data.getUint32(56)];
  const isPower = size >= LEAST_PAGE && (size & (size - 1)) === 0;
  const isKnown = Math.max(data.getUint8(18), data.getUint8(19)) <= BY_WAL;
  if (!isPower || usable < LEAST_USABLE || !isKnown || encoding === undefined) {
    throw because('broken');
  }
  return { size, usable, encoding, isByWal: data.getUint8(19) === BY_WAL };
};

export interface Pages {
  readonly size: number;
  /** Of each: at its end an extension of SQLite can have something of its own. */
  readonly usable: number;
  readonly count: number;
  readonly encoding: Head['encoding'];
  /** For whoever reads the rows, when they are not all that was written, or more than that. */
  readonly note?: string;
  /** So many come at once, as fast as one. */
  readonly near: number;
  /** What it takes to load these, in bytes. */
  cost(numbers: readonly number[]): number;
  load(numbers: readonly number[]): Promise<ReadonlyMap<number, Bytes>>;
}

interface Run {
  readonly from: number;
  to: number;
}

const runsOf = (numbers: Iterable<number>, gap: number): readonly Run[] => {
  const runs: Run[] = [];
  for (const number of [...new Set(numbers)].sort((a, b) => a - b)) {
    const run = runs.at(-1);
    if (run !== undefined && number - run.to <= gap) run.to = number + 1;
    else runs.push({ from: number, to: number + 1 });
  }
  return runs;
};

export const pagesOf = async (stage: Stage): Promise<Pages> => {
  const { source, still, t } = stage;
  const first = headOf(await still(source.read(0, HEAD)));
  const { size } = first;
  const file = source.at(await source.real());
  const [found, isOpen] = await Promise.all([
    first.isByWal ? walOf(stage, file.path, size) : undefined,
    isBegun(stage, file.path),
  ]);
  // What stood beside it may have been taken over since its first part came, or the change in it ended,
  // and nothing is there any more. Its later parts are refused then; the first one is here already.
  const now = source.at(source.path);
  if (!isSame(await still(now.head()), await source.head())) throw because('changed');
  const wal: Wal | undefined = found === 'tooLarge' ? undefined : found;
  const written = wal?.pages.get(1);
  const { usable, encoding } = written === undefined ? first : headOf(written);
  const count = wal?.count || Math.floor((await source.size()) / size);

  const kept = new Map<number, Bytes>();
  const known = (number: number): Bytes | undefined => wal?.pages.get(number) ?? kept.get(number);
  const missing = (numbers: readonly number[]): readonly Run[] =>
    runsOf(
      numbers.filter((number) => known(number) === undefined),
      REQUEST / size,
    );
  const keep = (number: number, bytes: Bytes): void => {
    kept.delete(number);
    kept.set(number, bytes);
    const [oldest] = kept.keys();
    if (oldest !== undefined && kept.size > MOST_COUNTED / size) kept.delete(oldest);
  };

  const most = `${MOST_WAL / 1024 ** 2} MB`;
  const notes = [
    ...(found === 'tooLarge' ? [t('look.grid.oldWal', { name: `${file.name}-wal`, most })] : []),
    ...(isOpen ? [t('look.grid.openJournal', { name: `${file.name}-journal` })] : []),
  ];
  return {
    ...{ size, usable, count, encoding, near: REQUEST / size },
    ...(notes.length > 0 && { note: notes.join(' ') }),
    cost: (numbers) =>
      missing(numbers).reduce((sum, { from, to }) => sum + REQUEST + (to - from) * size, 0),
    load: async (numbers) => {
      if (numbers.some((number) => number < 1 || number > count)) throw because('broken');
      const wanted = new Set(numbers);
      const out = new Map<number, Bytes>();
      for (const number of wanted) {
        const bytes = known(number);
        if (bytes !== undefined) out.set(number, bytes);
      }
      const read = async ({ from, to }: Run): Promise<void> => {
        const bytes = await still(source.read((from - 1) * size, (to - from) * size));
        for (let number = from; number < to; number += 1) {
          if (!wanted.has(number) || out.has(number)) continue;
          // Not a part of the others: one of them would hold all that came with it.
          const page = bytes.slice((number - from) * size, (number - from + 1) * size);
          if (page.length < size) throw because('broken');
          out.set(number, page);
        }
      };
      await Promise.all(missing(numbers).map(read));
      for (const [number, bytes] of out) if (!wal?.pages.has(number)) keep(number, bytes);
      return out;
    },
  };
};
