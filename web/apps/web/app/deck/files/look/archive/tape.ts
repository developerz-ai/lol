// An archive from its beginning to its end, as the reader of a tar goes through it. Here over a file,
// where what lies between two heads is not asked for; `packed.ts` has the one over what comes out of a
// gzip, where nothing can be left out. Neither goes on for ever: see the bounds.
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

export const NOTHING: Bytes = new Uint8Array(0);

/** So long nothing else happens on the page: no key, no scrolling. */
const LONGEST_MS = 30;
/** Lets the page have its turn, when it is time for that. */
export const turns = (): (() => Promise<void>) => {
  let last = performance.now();
  return async () => {
    if (performance.now() - last < LONGEST_MS) return;
    await new Promise((go) => setTimeout(go));
    last = performance.now();
  };
};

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

/** The first of what comes, and whether that is all of it. */
export const firstOf = async (tape: Tape, most: number): Promise<Part> => {
  const bytes = await tape.take(most + 1);
  if (bytes.length > most) return { bytes: bytes.subarray(0, most), end: 'more' };
  return { bytes, end: tape.end };
};
