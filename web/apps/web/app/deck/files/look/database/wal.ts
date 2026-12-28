// What was written last to a database that is in use. It stands in a file beside it until SQLite takes
// it over: whole pages, one after the other, each bound to all before it by a sum.
// https://www.sqlite.org/fileformat2.html#the_write_ahead_log
import { because, codeIn } from '../errors';
import type { Bytes, Source } from '../source';
import type { Stage } from '../viewer';

/** SQLite takes it over at 4 MB by itself. It is larger where a program has kept it from that. */
export const MOST_WAL = 16 * 1024 * 1024;
const HEAD = 32;
const FRAME_HEAD = 24;
/** Its last bit says which end of a number the sums begin with. */
const SIGN = 0x377f0682;
const VERSION = 3_007_000;
/** Of a file that is not overwritten: most of it can be from before the last time that began anew. */
const PIECE = 1024 * 1024;
/** So often it may have grown while it is read. */
const TRIES = 8;

export interface Wal {
  /** The newest of each page. */
  readonly pages: ReadonlyMap<number, Bytes>;
  /** Pages of the database since its last change; 0 when there was none that is still in here. */
  readonly count: number;
}

const view = (bytes: Bytes): DataView =>
  new DataView(bytes.buffer, bytes.byteOffset, bytes.byteLength);

/** Each part refuses a file that has grown since the first. This one may: what was read of it holds. */
class Growing {
  #source: Source;
  #tries = 0;

  constructor(
    private readonly stage: Stage,
    private readonly path: string,
  ) {
    this.#source = stage.source.at(path);
  }

  size(): Promise<number> {
    return this.stage.still(this.#source.size());
  }

  async read(at: number, length: number): Promise<Bytes> {
    for (;;) {
      try {
        return await this.stage.still(this.#source.read(at, length));
      } catch (error) {
        if (codeIn(error) !== 'changed' || this.#tries === TRIES) throw error;
        this.#tries += 1;
        this.#source = this.stage.source.at(this.path);
      }
    }
  }
}

type Sum = readonly [number, number];

const summed = (data: DataView, isLittle: boolean, from: number, to: number, sum: Sum): Sum => {
  let [a, b] = sum;
  for (let at = from; at < to; at += 8) {
    a = (a + data.getUint32(at, isLittle) + b) | 0;
    b = (b + data.getUint32(at + 4, isLittle) + a) | 0;
  }
  return [a, b];
};

const isSum = (data: DataView, at: number, [a, b]: Sum): boolean =>
  data.getInt32(at) === a && data.getInt32(at + 4) === b;

const salts = (data: DataView, at: number): string =>
  `${data.getUint32(at)} ${data.getUint32(at + 4)}`;

/** `undefined`: there is none, as when nobody has the database open. */
export const walOf = async (
  stage: Stage,
  pageSize: number,
): Promise<Wal | 'tooLarge' | undefined> => {
  const file = new Growing(stage, `${stage.source.path}-wal`);
  const size = await file.size().catch((error: unknown) => {
    if (codeIn(error) === 'not_found') return undefined;
    throw error;
  });
  if (size === undefined) return undefined;
  const pages = new Map<number, Bytes>();
  if (size < HEAD) return { pages, count: 0 };
  const head = view(await file.read(0, HEAD));
  const isLittle = head.getUint32(0) === SIGN;
  if (!isLittle && head.getUint32(0) !== SIGN + 1) return { pages, count: 0 };
  let sum = summed(head, isLittle, 0, HEAD - 8, [0, 0]);
  if (!isSum(head, HEAD - 8, sum)) return { pages, count: 0 };
  if (head.getUint32(4) !== VERSION || head.getUint32(8) !== pageSize) throw because('broken');

  const salt = salts(head, 16);
  const frame = FRAME_HEAD + pageSize;
  const most = Math.floor((MOST_WAL - HEAD) / frame);
  if (size >= HEAD + (most + 1) * frame) {
    // Without its end the rest is of no use: SQLite may have taken over what comes after.
    const after = view(await file.read(HEAD + most * frame, FRAME_HEAD));
    if (salts(after, 8) === salt) return 'tooLarge';
  }

  const open = new Map<number, Bytes>();
  let count = 0;
  const step = Math.max(1, Math.floor(PIECE / frame)) * frame;
  const end = Math.min(size, HEAD + most * frame);
  for (let next = HEAD; next + frame <= end; next += step) {
    const piece = await file.read(next, Math.min(step, end - next));
    const data = view(piece);
    for (let at = 0; at + frame <= piece.length; at += frame) {
      const number = data.getUint32(at);
      sum = summed(data, isLittle, at, at + 8, sum);
      sum = summed(data, isLittle, at + FRAME_HEAD, at + frame, sum);
      const isNext = number > 0 && salts(data, at + 8) === salt && isSum(data, at + 16, sum);
      if (!isNext) return { pages, count };
      open.set(number, piece.subarray(at + FRAME_HEAD, at + frame));
      const after = data.getUint32(at + 4);
      if (after === 0) continue;
      count = after;
      for (const [page, bytes] of open) pages.set(page, bytes);
      open.clear();
    }
    stage.progress(Math.min(end, next + step), end);
  }
  return { pages, count };
};
