// An archive from its beginning to its end, as the reader of a tar goes through it: over a file, where
// what lies between two heads is not asked for, and over what comes out of a gzip, where nothing can
// be left out. Neither goes on for ever: see the bounds.
import type { Bytes, Progress } from '../source';
import type { Parts } from '../zip';
import type { End, Part } from './held';

export interface Tape {
  /** Bytes before the place it is at. */
  readonly at: number;
  /** Why it gave fewer than it was asked for. */
  readonly end: End;
  /** Fewer where it ends. */
  take(length: number): Promise<Bytes>;
  skip(length: number): Promise<void>;
}

/** For one list, over the line: as much as the largest picture that is shown. */
export const MOST_READ = 64 * 1024 * 1024;
/** What of a gzip is gone through for its list: about a second of a fast machine. */
export const MOST_UNPACKED = 256 * 1024 * 1024;

const NOTHING: Bytes = new Uint8Array(0);

/** The first ones are there with the size of the file. */
const FIRST = 32 * 1024;
/** A head, and one or two before it that say more of the same file. */
const LEAST = 4 * 1024;
const LARGEST = 1024 * 1024;
/** Each is a way to the server and back, one after the other: minutes on a slow line. */
const MOST_WAYS = 2000;

/**
 * Over a file. Where the heads stand close to each other it reads twice as much each time, contents and
 * all; where a large file lies between two it leaves that out.
 */
export class FileTape implements Tape {
  at = 0;
  end: End = 'all';
  #from = 0;
  #held = NOTHING;
  #ahead = FIRST / 2;
  #ways = 0;
  #read = 0;

  constructor(
    private readonly source: Parts,
    private readonly size: number,
    private readonly progress?: Progress,
  ) {}

  async take(length: number): Promise<Bytes> {
    const next = this.#from + this.#held.length;
    if (this.at < this.#from || (this.at + length > next && next < this.size)) {
      await this.#load(length, this.at - next);
    }
    if (this.at > this.size) this.end = 'cut';
    const start = this.at - this.#from;
    const bytes = this.#held.subarray(start, start + length);
    this.at += bytes.length;
    return bytes;
  }

  async skip(length: number): Promise<void> {
    this.at += length;
  }

  async #load(length: number, gap: number): Promise<void> {
    this.#from = this.at;
    this.#held = NOTHING;
    if (this.#ways === MOST_WAYS || this.#read >= MOST_READ) {
      this.end = 'more';
      return;
    }
    this.#ahead = gap < this.#ahead ? Math.min(LARGEST, this.#ahead * 2) : LEAST;
    this.#held = await this.source.read(this.at, Math.max(length, this.#ahead));
    this.#ways += 1;
    this.#read += this.#held.length;
    this.progress?.(Math.min(this.at, this.size), this.size);
  }
}

/** What stands in a file from here to there: little at first, as often that is enough. */
export async function* piecesOf(source: Parts, from: number, to: number): AsyncGenerator<Bytes> {
  let length = FIRST;
  for (let at = from; at < to; ) {
    const piece = await source.read(at, Math.min(length, to - at));
    if (piece.length === 0) return;
    yield piece;
    at += piece.length;
    length = Math.min(LARGEST, length * 2);
  }
}

export type Pieces = () => AsyncIterator<Bytes>;

/** The same once more for each who asks, without asking for them again. The browser may put them aside. */
export const kept = (pieces: AsyncIterator<Bytes>): Pieces => {
  const all: Promise<Blob | undefined>[] = [];
  return async function* () {
    for (let nth = 0; ; nth += 1) {
      all[nth] ??= pieces
        .next()
        .then(({ done, value }) => (done === true ? undefined : new Blob([value])));
      const piece = await all[nth];
      if (piece === undefined) return;
      yield new Uint8Array(await piece.arrayBuffer());
    }
  };
};

/** A browser unpacks all of what it is given before it looks up, and that can be a thousand times as much. */
const SLICE = 16 * 1024;
/** After so many the page has its turn. */
const TURN = 8 * 1024 * 1024;

export interface Unpacking {
  readonly format: CompressionFormat;
  /** How far it goes, unpacked; and packed, as that can be much and nothing comes of it. */
  readonly most: number;
  readonly mostPacked?: number;
  readonly signal: AbortSignal;
  readonly onPacked?: (bytes: number) => void;
}

/** Over what is packed. It is counted as it comes, whatever the file says of its size. */
export class PackedTape implements Tape {
  at = 0;
  end: End = 'all';
  readonly #reader: ReadableStreamDefaultReader<Bytes>;
  #held = NOTHING;
  #came = 0;
  #turn = TURN;
  #packed = 0;
  /** The file could not be read: that is another matter than one that is cut. */
  #failure: { readonly error: unknown } | undefined;

  constructor(
    pieces: AsyncIterator<Bytes>,
    private readonly how: Unpacking,
  ) {
    let left = NOTHING;
    const { mostPacked = 2 * MOST_READ, onPacked } = how;
    const packed = new ReadableStream<Bytes>(
      {
        pull: async (into) => {
          try {
            if (left.length === 0) {
              if (this.#packed >= mostPacked) this.end = 'more';
              else left = (await pieces.next()).value ?? NOTHING;
              this.#packed += left.length;
              onPacked?.(this.#packed);
            }
          } catch (error) {
            this.#failure = { error };
            throw error;
          }
          if (left.length === 0) into.close();
          else into.enqueue(left.subarray(0, SLICE));
          left = left.subarray(SLICE);
        },
      },
      { highWaterMark: 0 },
    );
    this.#reader = packed.pipeThrough(new DecompressionStream(how.format)).getReader();
  }

  async take(length: number): Promise<Bytes> {
    const parts: Bytes[] = [];
    let got = 0;
    while (got < length && (await this.#fill())) {
      const part = this.#held.subarray(0, length - got);
      this.#held = this.#held.subarray(part.length);
      parts.push(part);
      got += part.length;
    }
    this.at += got;
    const [first = NOTHING] = parts;
    if (parts.length < 2) return first;
    const out = new Uint8Array(got);
    let at = 0;
    for (const part of parts) {
      out.set(part, at);
      at += part.length;
    }
    return out;
  }

  async skip(length: number): Promise<void> {
    let left = length;
    while (left > 0 && (await this.#fill())) {
      const part = Math.min(left, this.#held.length);
      this.#held = this.#held.subarray(part);
      this.at += part;
      left -= part;
    }
    if (left > 0 && this.end === 'all') this.end = 'cut';
  }

  /** Nothing more is asked for. */
  close(): void {
    // It fails where the stream has failed, and that was said to whoever read it.
    this.#reader.cancel().catch(() => undefined);
  }

  /** Whether there is something. */
  async #fill(): Promise<boolean> {
    const { signal, most } = this.how;
    while (this.#held.length === 0) {
      signal.throwIfAborted();
      if (this.#came >= most) {
        this.end = 'more';
        return false;
      }
      try {
        const { done, value } = await this.#reader.read();
        if (done) {
          this.end = 'all';
          return false;
        }
        this.#held = value;
      } catch {
        signal.throwIfAborted();
        if (this.#failure !== undefined) throw this.#failure.error;
        if (this.end === 'all') this.end = 'cut';
        return false;
      }
      this.#came += this.#held.length;
      if (this.#came >= this.#turn) {
        this.#turn = this.#came + TURN;
        await new Promise((go) => setTimeout(go));
      }
    }
    return true;
  }
}

/** The first of what comes, and whether that is all of it. */
export const firstOf = async (tape: Tape, most: number): Promise<Part> => {
  const bytes = await tape.take(most + 1);
  if (bytes.length > most) return { bytes: bytes.subarray(0, most), end: 'more' };
  return { bytes, end: tape.end };
};
