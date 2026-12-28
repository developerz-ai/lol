// What is packed, cut into the parts a browser is given one by one. A gzip can be several, one behind
// the other (`cat a.gz b.gz`, bgzip), or have zeros behind it. A browser fails there, and what it had
// just unpacked is lost. So a part ends wherever one of them may end, and nothing is in it after that.
import type { Bytes } from '../source';
import { NOTHING } from './tape';

/** A browser unpacks all of what it is given before it looks up, and that can be a thousand times as much. */
const SLICE = 16 * 1024;
/** What a gzip begins with, and what is said at its end: a sum, and its size to the 32nd bit. */
const [HEAD, FOOT] = [10, 8];
/** Of nothing packed the foot is zeros, and so can be the last bits before it. */
const MOST_ZEROS = FOOT + 4;

/** `1F 8B`, packed by deflate, no unknown flag, and what every program writes in the last two of its head. */
export const isMember = (bytes: Uint8Array, at: number): boolean => {
  if (at + HEAD > bytes.length || bytes[at] !== 0x1f || bytes[at + 1] !== 0x8b) return false;
  const [method = 0, flags = 0] = bytes.subarray(at + 2, at + 4);
  const [level = 0, system = 0] = bytes.subarray(at + 8, at + HEAD);
  return method === 8 && flags < 32 && (level & 0xf9) === 0 && (system < 14 || system === 255);
};

const isZero = (byte: number): boolean => byte === 0;

export interface Slicing {
  /** Packed bytes to read; there may be some more. */
  readonly most: number;
  readonly isGzip: boolean;
  readonly onPacked?: ((bytes: number) => void) | undefined;
}

export class Slices {
  /** There is more than is read here. */
  isSpent = false;
  #left = NOTHING;
  #isOver = false;
  #read = 0;
  /** The last bytes that were given, before the last slice. */
  #foot: readonly number[] = [];
  #last = NOTHING;
  /** Of the zeros at the end of what was given. */
  #zeros = 0;

  constructor(
    private readonly pieces: AsyncIterator<Bytes>,
    private readonly how: Slicing,
  ) {}

  async next(): Promise<Bytes | undefined> {
    // A head is not to be parted by the end of a piece.
    while (this.#left.length < HEAD && !this.#isOver) await this.#more();
    if (this.#left.length === 0) return undefined;
    const length = this.how.isGzip ? this.#length() : SLICE;
    const slice = this.#left.subarray(0, length);
    this.#left = this.#left.subarray(slice.length);
    this.#foot = [...this.#foot, ...this.#last.subarray(-FOOT)].slice(-FOOT);
    this.#last = slice;
    this.#zeros = slice.every(isZero) ? this.#zeros + slice.length : 0;
    return slice;
  }

  /** Whether a gzip of this size may have ended before the last slice. */
  isEnd(size: number): boolean {
    const said = this.#foot.slice(-4).reduceRight((sum, byte) => sum * 256 + byte, 0);
    return this.#foot.length === FOOT && said === size % 2 ** 32;
  }

  /** Whether there is nothing but zeros in this one and in all that comes after it. */
  async areZeros(slice: Bytes): Promise<boolean> {
    if (!slice.every(isZero)) return false;
    while (this.#left.every(isZero)) {
      if (this.#isOver) return true;
      this.#left = NOTHING;
      await this.#more();
    }
    return false;
  }

  async #more(): Promise<void> {
    const { value } = await this.pieces.next();
    const piece: Bytes = value ?? NOTHING;
    this.isSpent = piece.length > 0 && this.#read >= this.how.most;
    this.#isOver = piece.length === 0 || this.isSpent;
    if (this.#isOver) return;
    this.#read += piece.length;
    this.how.onPacked?.(this.#read);
    const left = this.#left;
    this.#left = new Uint8Array(left.length + piece.length);
    this.#left.set(left);
    this.#left.set(piece, left.length);
  }

  /** Of the next slice. */
  #length(): number {
    const all = this.#left.length;
    const most = Math.min(SLICE, this.#isOver ? all : all - HEAD + 1);
    const here = this.#left.subarray(0, most + HEAD);
    for (let at = here.indexOf(0x1f, 1); at > 0 && at < most; at = here.indexOf(0x1f, at + 1)) {
      if (isMember(here, at)) return at;
    }
    // A head stays in one, though it can end with zeros: by that it is known when a browser fails at it.
    const least = isMember(here, 0) ? HEAD : 0;
    let end = Math.max(least, most);
    while (end > least && here[end - 1] === 0) end -= 1;
    if (end > 0) return end;
    // What a gzip ends with can be zeros itself: as far as that goes they are given one by one.
    return this.#zeros < MOST_ZEROS ? 1 : most;
  }
}
