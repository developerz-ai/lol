// What comes out of something packed, piece by piece, as far as somebody asks. The browser unpacks.
import type { Bytes } from '../source';
import type { Parts } from '../zip';
import type { End } from './held';
import { isMember, Slices } from './slices';
import { MOST_READ, NOTHING, type Tape, turns } from './tape';

/** The first ones are there with the size of the file. */
const FIRST = 32 * 1024;
const LARGEST = 1024 * 1024;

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

/** Each is a stream of its own to the browser, and there can be a million with nothing in them. */
const MOST_MEMBERS = 20_000;

export interface Unpacking {
  readonly format: CompressionFormat;
  /** How far it goes, unpacked; and packed, as that can be much and nothing comes of it. */
  readonly most: number;
  readonly mostPacked?: number;
  readonly signal: AbortSignal;
  readonly onPacked?: (bytes: number) => void;
}

/** It is counted as it comes, whatever the file says of its size. */
export class PackedTape implements Tape {
  at = 0;
  end: End = 'all';
  /** Streams that were begun: with nothing in them they take their time all the same. */
  members = 1;
  readonly #slices: Slices;
  readonly #turn = turns();
  #reader: ReadableStreamDefaultReader<Bytes>;
  /** What the browser has at hand: where it fails, it fails at this. */
  #given: Bytes | undefined;
  /** What this stream was begun with: where it fails at that, nothing has ended before it. */
  #first: Bytes | undefined;
  #held = NOTHING;
  #came = 0;
  /** Of all that came what belongs to this member of a gzip. */
  #length = 0;
  /** The file could not be read: that is another matter than one that is cut. */
  #failure: { readonly error: unknown } | undefined;

  constructor(
    pieces: AsyncIterator<Bytes>,
    private readonly how: Unpacking,
  ) {
    const { mostPacked = 2 * MOST_READ, onPacked, format } = how;
    this.#slices = new Slices(pieces, { most: mostPacked, isGzip: format === 'gzip', onPacked });
    this.#reader = this.#begin();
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

  /** A new stream, with what the last one did not want. */
  #begin(first?: Bytes): ReadableStreamDefaultReader<Bytes> {
    const { readable, writable } = new DecompressionStream(this.how.format);
    this.#length = 0;
    this.#first = first;
    void this.#feed(writable.getWriter(), first);
    return readable.getReader();
  }

  async #feed(into: WritableStreamDefaultWriter<BufferSource>, first?: Bytes): Promise<void> {
    try {
      for (let slice = first; ; slice = undefined) {
        slice ??= await this.#slices.next().catch((error: unknown) => {
          this.#failure = { error };
          throw error;
        });
        this.#given = slice;
        if (slice === undefined) break;
        // It is taken when all that came of the ones before is out.
        await into.write(slice);
      }
      await into.close();
    } catch (error) {
      // Whoever reads hears of it, also when it was the file that failed.
      await into.abort(error).catch(() => undefined);
    }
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
          // That it is cut was found by somebody who wanted more, and it stays so.
          if (this.#slices.isSpent) this.end = 'more';
          return false;
        }
        this.#held = value;
      } catch {
        signal.throwIfAborted();
        if (this.#failure !== undefined) throw this.#failure.error;
        if (!(await this.#goOn())) return false;
      }
      this.#came += this.#held.length;
      this.#length += this.#held.length;
      await this.#turn();
    }
    return true;
  }

  /**
   * It failed. A gzip can be several, one behind the other, and a browser takes only the first: where that
   * one is complete, the next one is begun. Zeros are what a tape or a disk is filled up with.
   */
  async #goOn(): Promise<boolean> {
    const given = this.#given;
    const isNext = given !== undefined && given !== this.#first;
    const isComplete = isNext && this.#slices.isEnd(this.#length);
    if (isComplete && isMember(given, 0)) {
      this.members += 1;
      if (this.members <= MOST_MEMBERS) {
        this.#reader = this.#begin(given);
        return true;
      }
      this.end = 'more';
    } else if (isComplete && (await this.#slices.areZeros(given))) {
      if (this.#slices.isSpent) this.end = 'more';
    } else this.end = this.#slices.isSpent ? 'more' : 'cut';
    return false;
  }
}
