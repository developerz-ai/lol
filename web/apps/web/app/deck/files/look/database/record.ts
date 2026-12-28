// A row as SQLite writes it: the kinds of its values, then the values. What does not fit on its page
// goes on elsewhere, page after page. https://www.sqlite.org/fileformat2.html#record_format
import { because } from '../errors';
import type { Bytes } from '../source';
import type { Pages } from './pages';

/** As many as SQLite makes, unless it was built for more. */
export const MOST_COLUMNS = 2000;
/** The kinds of so many values, and there is no more of them. */
const MOST_KINDS = 9 * (MOST_COLUMNS + 1);
/** Of a value of bytes. */
export const MOST_BYTES = 16;

/** `null`, an integer, a number with a point, a text or bytes. */
export type Value = null | bigint | number | string | Bytes;

export interface Field {
  readonly value: Value;
  /** In the file; `value` has fewer where it was cut. */
  readonly size: number;
  readonly isCut: boolean;
}
/** It is so far into its row that it was not read. */
export type Far = 'far';

export interface Payload {
  /** The number SQLite knows the row by; a table without such numbers has none. */
  readonly key: bigint | undefined;
  readonly size: number;
  /** What stands on the page itself. */
  readonly here: Bytes;
  /** The page it goes on at, or 0. */
  readonly next: number;
}

export interface Row {
  readonly key: bigint | undefined;
  readonly fields: readonly (Field | Far)[];
}

/** How much of it is read, in bytes. */
export interface Limits {
  /** Of a text. */
  readonly text: number;
  /** Of all of a row. */
  readonly row: number;
}

/** Numbers of one to nine bytes, one after the other. */
export class Cursor {
  constructor(
    private readonly bytes: Bytes,
    public at: number,
  ) {}

  #next(): number {
    const byte = this.bytes[this.at];
    if (byte === undefined) throw because('broken');
    this.at += 1;
    return byte;
  }

  /** Of one above 2^53 only that it is that large. */
  number(): number {
    let value = 0;
    for (let read = 0; read < 8; read += 1) {
      const byte = this.#next();
      value = value * 128 + (byte & 127);
      if (byte < 128) return value;
    }
    return value * 256 + this.#next();
  }

  exact(): bigint {
    let value = 0n;
    for (let read = 0; read < 8; read += 1) {
      const byte = this.#next();
      value = (value << 7n) | BigInt(byte & 127);
      if (byte < 128) return value;
    }
    return BigInt.asIntN(64, (value << 8n) | BigInt(this.#next()));
  }
}

interface Need {
  readonly payload: Payload;
  readonly length: number;
}

/** The first `length` bytes of each. Where one goes on is known page by page; mostly it is the next. */
const filled = async (pages: Pages, needs: readonly Need[]): Promise<readonly Bytes[]> => {
  const room = pages.usable - 4;
  const all = needs.map(({ payload, length }) => {
    if (length <= payload.here.length) return { out: payload.here, got: length, next: 0, length };
    const out = new Uint8Array(length);
    out.set(payload.here);
    return { out, got: payload.here.length, next: payload.next, length, seen: new Set<number>() };
  });
  for (;;) {
    const open = all.filter(({ got, length }) => got < length);
    if (open.length === 0) return all.map(({ out }) => out);
    const near = open.flatMap(({ got, length, next }) => {
      const more = Array.from({ length: Math.ceil((length - got) / room) }, (_, at) => next + at);
      return more.filter((number) => number === next || number <= pages.count);
    });
    const loaded = await pages.load(near);
    for (const one of open) {
      while (one.got < one.length) {
        const page = loaded.get(one.next);
        if (page === undefined) break;
        if (one.seen?.has(one.next)) throw because('broken');
        one.seen?.add(one.next);
        const part = page.subarray(4, 4 + Math.min(room, one.length - one.got));
        one.out.set(part, one.got);
        one.got += part.length;
        one.next = new DataView(page.buffer, page.byteOffset).getUint32(0);
      }
    }
  }
};

interface Place {
  readonly kind: number;
  readonly at: number;
  readonly size: number;
}

/** Of the kinds 0 to 9; the values of the last two are the kinds themselves. */
const SIZES = [0, 1, 2, 3, 4, 6, 8, 8, 0, 0] as const;
const REAL = 7;
const FIRST_FREE = 12;

const sizeOf = (kind: number): number => {
  const size = kind < FIRST_FREE ? SIZES[kind] : Math.floor((kind - FIRST_FREE) / 2);
  if (size === undefined) throw because('broken');
  return size;
};
const isText = (kind: number): boolean => kind >= FIRST_FREE && kind % 2 === 1;

const placesOf = (kinds: Bytes, whole: number): readonly Place[] => {
  const cursor = new Cursor(kinds, 0);
  let at = cursor.number();
  const places: Place[] = [];
  while (cursor.at < kinds.length) {
    const kind = cursor.number();
    const size = sizeOf(kind);
    places.push({ kind, at, size });
    at += size;
    if (at > whole) throw because('broken');
    if (places.length > MOST_COLUMNS) throw because('tooLong');
  }
  return places;
};

const takenOf = ({ kind, size }: Place, limits: Limits): number =>
  Math.min(size, isText(kind) ? limits.text : MOST_BYTES);

const integer = (bytes: Bytes): bigint => {
  if (bytes.length === 8) return new DataView(bytes.buffer, bytes.byteOffset).getBigInt64(0);
  const [first = 0, ...more] = bytes;
  return BigInt(more.reduce((sum, byte) => sum * 256 + byte, first > 127 ? first - 256 : first));
};

const valueIn = (kind: number, bytes: Bytes, isCut: boolean, decoder: TextDecoder): Value => {
  if (kind === 0) return null;
  if (kind === REAL) {
    const value = new DataView(bytes.buffer, bytes.byteOffset).getFloat64(0);
    return Number.isNaN(value) ? null : value;
  }
  if (kind < 8) return integer(bytes);
  if (kind < FIRST_FREE) return BigInt(kind - 8);
  if (!isText(kind)) return bytes;
  // Cut anywhere, so its last letter may be half of one.
  return isCut
    ? new TextDecoder(decoder.encoding).decode(bytes, { stream: true })
    : decoder.decode(bytes);
};

/** How many values each has. */
const kindsOf = async (
  pages: Pages,
  payloads: readonly Payload[],
): Promise<readonly (readonly Place[])[]> => {
  const needs = payloads.map((payload) => {
    const length = new Cursor(payload.here, 0).number();
    if (length > Math.min(payload.size, MOST_KINDS)) throw because('broken');
    return { payload, length };
  });
  const all = await filled(pages, needs);
  return needs.map(({ payload, length }, at) =>
    placesOf((all[at] ?? payload.here).subarray(0, length), payload.size),
  );
};

/** Values of the row that has most of them. */
export const widestOf = async (pages: Pages, payloads: readonly Payload[]): Promise<number> =>
  (await kindsOf(pages, payloads)).reduce((most, { length }) => Math.max(most, length), 0);

export const recordsOf = async (
  pages: Pages,
  payloads: readonly Payload[],
  limits: Limits,
): Promise<readonly Row[]> => {
  const all = await kindsOf(pages, payloads);
  const isNear = (place: Place): boolean => place.at + takenOf(place, limits) <= limits.row;
  const needs = payloads.map((payload, row) => ({
    payload,
    length: (all[row] ?? []).reduce(
      (most, place) => (isNear(place) ? Math.max(most, place.at + takenOf(place, limits)) : most),
      0,
    ),
  }));
  const bytes = await filled(pages, needs);
  const decoder = new TextDecoder(pages.encoding);
  return payloads.map(({ key, here }, row) => {
    const own = bytes[row] ?? here;
    const fields = (all[row] ?? []).map((place): Field | Far => {
      if (!isNear(place)) return 'far';
      const taken = takenOf(place, limits);
      const isCut = taken < place.size;
      const part = own.subarray(place.at, place.at + taken);
      return { value: valueIn(place.kind, part, isCut, decoder), size: place.size, isCut };
    });
    return { key, fields };
  });
};
