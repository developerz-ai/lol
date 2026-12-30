// Thrift as the heads and the foot of a Parquet file are written in it, the compact way. A field that
// nobody asks for is gone over and not kept: statistics are most of it.
// https://github.com/apache/thrift/blob/master/doc/specs/thrift-compact-protocol.md
import { because } from '../../errors';
import type { Bytes } from '../../source';

const [YES, NO, BYTE, WHOLE_16, WHOLE_32, WHOLE_64, REAL] = [1, 2, 3, 4, 5, 6, 7];
const [WORDS, LIST, SET, MAP, STRUCT, UUID] = [8, 9, 10, 11, 12, 13];
/** Of each kind the largest there is, with its sign in the last bit. */
const MOST: Readonly<Record<number, number>> = {
  [WHOLE_16]: 2 ** 16 - 1,
  [WHOLE_32]: 2 ** 32 - 1,
  [WHOLE_64]: Number.MAX_SAFE_INTEGER,
};
/** Structs and lists in each other: some ten times what a foot has. */
const MOST_DEEP = 64;
/** Kept of all lists: five thousand columns in a hundred groups of rows. One with nothing in it is a byte. */
const MOST_LISTED = 500_000;

/** How a value is read. */
type Read<T> = (from: Thrift) => T;
/** Of each field that is asked for, by its number. */
type Fields = Readonly<Record<number, Read<unknown>>>;
type Found<F extends Fields> = {
  -readonly [K in keyof F]?: F[K] extends Read<infer T> ? T : never;
};

const decoder = new TextDecoder();

export class Thrift {
  at = 0;
  /** Of the value that comes next. */
  #kind = STRUCT;
  #deep = 0;
  #listed = 0;

  constructor(private readonly bytes: Bytes) {}

  /** Those fields that are asked for, as far as they are there. */
  struct<F extends Fields>(fields: F): Found<F> {
    this.#hold(STRUCT);
    const found: Found<F> = {};
    this.#deep += 1;
    if (this.#deep > MOST_DEEP) throw because('broken');
    let field = 0;
    for (;;) {
      const head = this.#byte();
      if (head === 0) break;
      field = head >> 4 === 0 ? this.#signed(2 ** 16 - 1) : field + (head >> 4);
      this.#kind = head & 15;
      const read = Object.hasOwn(fields, field) ? fields[field] : undefined;
      if (read === undefined) this.#skip();
      else found[field as keyof F] = read(this) as Found<F>[keyof F];
    }
    this.#deep -= 1;
    return found;
  }

  list<T>(each: Read<T>): readonly T[] {
    const all: T[] = [];
    this.#each(() => {
      this.#listed += 1;
      if (this.#listed > MOST_LISTED) throw because('tooLong');
      all.push(each(this));
    });
    return all;
  }

  #each(read: () => void): void {
    if (this.#kind !== SET) this.#hold(LIST);
    const head = this.#byte();
    const size = head >> 4 === 15 ? this.#varint() : head >> 4;
    for (let nth = 0; nth < size; nth += 1) {
      this.#kind = head & 15;
      read();
    }
  }

  /** One that is larger than its kind, or than a number is exact, is none. */
  whole(): number {
    if (this.#kind === BYTE) return (this.#byte() << 24) >> 24;
    const most = MOST[this.#kind];
    if (most === undefined) throw because('broken');
    return this.#signed(most);
  }

  words(): string {
    this.#hold(WORDS);
    return decoder.decode(this.#take(this.#varint()));
  }

  flag(): boolean {
    if (this.#kind !== NO) this.#hold(YES);
    return this.#kind === YES;
  }

  #hold(kind: number): void {
    if (this.#kind !== kind) throw because('broken');
  }

  #take(length: number): Bytes {
    const from = this.at;
    if (from + length > this.bytes.length) throw because('broken');
    this.at += length;
    return this.bytes.subarray(from, this.at);
  }

  #byte(): number {
    const byte = this.bytes[this.at];
    if (byte === undefined) throw because('broken');
    this.at += 1;
    return byte;
  }

  /** Seven bits in each byte, the last ones first. Of one that is gone over nobody asks how large it is. */
  #varint(most = Number.MAX_SAFE_INTEGER): number {
    let value = 0;
    for (let place = 1; place < 2 ** 70; place *= 128) {
      const byte = this.#byte();
      value += (byte & 127) * place;
      if (byte > 127) continue;
      if (value > most) break;
      return value;
    }
    throw because('broken');
  }

  /** One below zero is written as an odd one. */
  #signed(most: number): number {
    const value = this.#varint(most);
    return value % 2 === 0 ? value / 2 : -(value + 1) / 2;
  }

  #skip(): void {
    switch (this.#kind) {
      case YES:
      case NO:
        return;
      case BYTE:
        this.#take(1);
        return;
      case WHOLE_16:
      case WHOLE_32:
      case WHOLE_64:
        this.#varint(Infinity);
        return;
      case REAL:
        this.#take(8);
        return;
      case WORDS:
        this.#take(this.#varint());
        return;
      case UUID:
        this.#take(16);
        return;
      case LIST:
      case SET:
        this.#inside(() => this.#each(() => this.#skipOne()));
        return;
      case MAP:
        this.#inside(() => this.#skipMap());
        return;
      case STRUCT:
        this.struct({});
        return;
      default:
        throw because('broken');
    }
  }

  /** In a list and in a map a yes or no is a byte of its own. */
  #skipOne(): void {
    if (this.#kind === YES || this.#kind === NO) this.#take(1);
    else this.#skip();
  }

  #skipMap(): void {
    const size = this.#varint();
    const kinds = size === 0 ? 0 : this.#byte();
    for (let nth = 0; nth < size; nth += 1) {
      for (const kind of [kinds >> 4, kinds & 15]) {
        this.#kind = kind;
        this.#skipOne();
      }
    }
  }

  #inside(read: () => void): void {
    this.#deep += 1;
    if (this.#deep > MOST_DEEP) throw because('broken');
    read();
    this.#deep -= 1;
  }
}

export const whole: Read<number> = (from) => from.whole();
export const words: Read<string> = (from) => from.words();
export const flag: Read<boolean> = (from) => from.flag();
