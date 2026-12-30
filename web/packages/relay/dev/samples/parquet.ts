// A Parquet file as programs that work with tables write it: https://parquet.apache.org/docs/file-format/
// Its heads and its foot are in Thrift: a field is its number, its kind and its value.
import { gzipSync } from 'node:zlib';
import { type Bytes, bytesOf, joined, number32 } from './bytes';

/** What a field holds, and its kind before it. */
type Value = readonly [kind: number, bytes: Bytes];
/** By their numbers, in their order; one without a value is not written. */
type Fields = Readonly<Record<number, Value | undefined>>;

const varint = (value: number): Bytes => {
  const bytes: number[] = [];
  let left = value;
  for (; left > 127; left = Math.floor(left / 128)) bytes.push((left % 128) + 128);
  return Uint8Array.from([...bytes, left]);
};
/** One below zero is an odd one. */
const signed = (value: number): Bytes => varint(value < 0 ? -2 * value - 1 : 2 * value);

export const whole = (value: number): Value => [5, signed(value)];
export const large = (value: number): Value => [6, signed(value)];
export const flag = (is: boolean): Value => [is ? 1 : 2, new Uint8Array()];
export const words = (value: string | Uint8Array): Value => {
  const bytes = typeof value === 'string' ? bytesOf(value) : value;
  return [8, joined(varint(bytes.length), bytes)];
};
export const struct = (fields: Fields): Value => {
  let last = 0;
  const parts = Object.entries(fields).flatMap(([name, value]) => {
    if (value === undefined) return [];
    const [kind, bytes] = value;
    const step = Number(name) - last;
    last += step;
    const head = step < 16 ? [step * 16 + kind] : [kind, ...signed(last)];
    return [Uint8Array.from(head), bytes];
  });
  return [12, joined(...parts, new Uint8Array(1))];
};
export const list = (values: readonly Value[], kind = 12): Value => {
  const many = values.length;
  const head = many < 15 ? [many * 16 + kind] : [240 + kind, ...varint(many)];
  return [9, joined(Uint8Array.from(head), ...values.map(([, bytes]) => bytes))];
};

export const [BOOLEAN, INT32, INT64, INT96, FLOAT, DOUBLE, BINARY, FIXED] = [
  0, 1, 2, 3, 4, 5, 6, 7,
];
const [SNAPPY, GZIP, ZSTD] = [1, 2, 6];
const [PLAIN, RLE, BY_DICTIONARY] = [0, 3, 8];

/** Packed by nothing: Snappy may say of all of it that it stands there as it is. */
export const snappy = (bytes: Uint8Array): Bytes => {
  const parts: Uint8Array[] = [varint(bytes.length)];
  for (let at = 0; at < bytes.length; at += 65_536) {
    const part = bytes.subarray(at, at + 65_536);
    const long = part.length - 1;
    parts.push(Uint8Array.from([61 << 2, long & 255, long >> 8]), part);
  }
  return joined(...parts);
};

const pack = (bytes: Bytes, codec: number): Bytes => {
  if (codec === SNAPPY) return snappy(bytes);
  if (codec === ZSTD) return new Uint8Array(Bun.zstdCompressSync(bytes));
  return codec === GZIP ? new Uint8Array(gzipSync(bytes)) : bytes;
};

/** One behind the other with nothing before them, each in so many bits, the lowest first. */
const bare = (values: readonly number[], bits: number): Bytes => {
  const out = new Uint8Array(Math.ceil((values.length * bits) / 8));
  for (const [nth, value] of values.entries()) {
    for (let bit = 0; bit < bits; bit += 1) {
      const at = nth * bits + bit;
      if ((value >> bit) & 1) out[at >> 3] = (out[at >> 3] ?? 0) | (1 << (at & 7));
    }
  }
  return out;
};

/** The same in eights, and before them how many eights that is. */
export const inBits = (values: readonly number[], bits: number): Bytes => {
  const groups = Math.ceil(values.length / 8);
  const all = Array.from({ length: groups * 8 }, (_, at) => values[at] ?? 0);
  return joined(varint(groups * 2 + 1), bare(all, bits));
};

export interface Written {
  readonly name: string;
  readonly type: number;
  /** Each as its bytes are written, or nothing. Of a boolean it is one byte, of a text all but its length. */
  readonly values: readonly (Uint8Array | undefined)[];
  /** More of what its schema says, from the sixth field on, and its length in the second. */
  readonly as?: Fields;
  readonly codec?: number;
  readonly isByWords?: boolean;
  /** Pages of the second kind. */
  readonly isSecond?: boolean;
  /** In place of what is said of its values: `encoding` and what they are written as. */
  readonly other?: readonly [encoding: number, bytes: Bytes];
  /** So many rows in a page. */
  readonly per?: number;
  /** It and what it stands in, as far as that may be missing. */
  readonly depth?: number;
  /** What is said to be its least value. */
  readonly least?: string;
  /** What a page says in place of what is so. */
  readonly said?: {
    /** How long it is, unpacked and packed. */
    readonly size?: number;
    readonly packed?: number;
    /** How it is written which values are missing. */
    readonly levelsBy?: number;
    /** Of the second kind: how long that is. */
    readonly levels?: number;
    /** Of the second kind: that its values are not packed, whatever the column says. */
    readonly isLoose?: boolean;
    /** Of the second kind: what stands before the levels, of how often each value is there. */
    readonly others?: Bytes;
  };
  /** More of what the foot says of it. */
  readonly foot?: Fields;
}

const plain = (type: number, values: readonly Uint8Array[]): Bytes => {
  if (type === BOOLEAN) {
    return bare(
      values.map(([is = 0]) => is),
      1,
    );
  }
  if (type !== BINARY) return joined(...values);
  return joined(...values.flatMap((value) => [number32(value.length, true), value]));
};

const pageOf = (column: Written, some: Written['values'], known: readonly string[]): Bytes => {
  const { type, codec = 0, isSecond = false, other, depth = 1, least = '', said = {} } = column;
  const { levelsBy = RLE, isLoose = false, others = new Uint8Array() } = said;
  const there = some.filter((value) => value !== undefined);
  // Every other one is missing with what it stands in, and the rest by themselves.
  const missing = (at: number): number => (at % 2 === 0 ? depth - 1 : 0);
  const levels = inBits(
    some.map((value, at) => (value === undefined ? missing(at) : depth)),
    32 - Math.clz32(depth),
  );
  const bits = Math.max(1, Math.ceil(Math.log2(known.length)));
  const named = known.length > 0 ? there.map((value) => known.indexOf(String(value))) : [];
  const [encoding, values] = other ?? [
    known.length > 0 ? BY_DICTIONARY : PLAIN,
    known.length > 0 ? joined(Uint8Array.of(bits), inBits(named, bits)) : plain(type, there),
  ];
  const first = joined(number32(levels.length, true), levels, values);
  // Of nothing the second kind has nothing, also where something would say so.
  const packed = isLoose || values.length === 0 ? values : pack(values, codec);
  const body = isSecond ? joined(others, levels, packed) : pack(first, codec);
  const size = isSecond ? others.length + levels.length + values.length : first.length;
  const statistics = struct({ 3: large(some.length - there.length), 5: words(least) });
  const count = whole(some.length);
  const head = isSecond
    ? {
        8: struct({
          ...{ 1: count, 2: whole(some.length - there.length), 3: count, 4: whole(encoding) },
          ...{
            5: whole(said.levels ?? levels.length),
            6: whole(others.length),
            7: flag(!isLoose),
            8: statistics,
          },
        }),
      }
    : {
        5: struct({
          1: count,
          2: whole(encoding),
          3: whole(levelsBy),
          4: whole(RLE),
          5: statistics,
        }),
      };
  const page = struct({
    1: whole(isSecond ? 3 : 0),
    ...{ 2: whole(said.size ?? size), 3: whole(said.packed ?? body.length), ...head },
  });
  return joined(page[1], body);
};

/** Each column in one part, all with nothing or one value a row. */
const chunkOf = (column: Written, some: Written['values']) => {
  const { type, codec = 0, isByWords = false, per = 1000 } = column;
  const words = isByWords ? some : [];
  const each = new Map(words.flatMap((value) => (value ? [[String(value), value] as const] : [])));
  const known = [...each.keys()];
  const all = plain(type, [...each.values()]);
  const packed = pack(all, codec);
  const said = struct({ 1: whole(known.length), 2: whole(PLAIN), 3: flag(false) });
  const head = struct({ 1: whole(2), 2: whole(all.length), 3: whole(packed.length), 7: said })[1];
  const dictionary = isByWords ? joined(head, packed) : new Uint8Array();
  const pages: Bytes[] = [];
  for (let at = 0; at < some.length; at += per) {
    pages.push(pageOf(column, some.slice(at, at + per), known));
  }
  return { dictionary, bytes: joined(dictionary, ...pages) };
};

/** An element of the schema that has no others in it. */
export const leaf = (
  { name, type, as }: Pick<Written, 'name' | 'type' | 'as'>,
  repetition = 1,
): Value => struct({ 1: whole(type), 3: whole(repetition), 4: words(name), ...as });
export const branch = (name: string, children: number, more: Fields = {}): Value =>
  struct({ 3: whole(1), 4: words(name), 5: whole(children), ...more });

export interface How {
  /** So many rows in a group. */
  readonly per?: number;
  /** In place of a schema with each column by itself, and how many of these stand in nothing else. */
  readonly schema?: readonly Value[];
  readonly top?: number;
}

export const parquetOf = (columns: readonly Written[], how: How = {}): Bytes => {
  const { per = 1_000_000, schema = columns.map((column) => leaf(column)) } = how;
  const parts: Uint8Array[] = [bytesOf('PAR1')];
  let at = 4;
  const rows = columns[0]?.values.length ?? 0;
  const groups: Value[] = [];
  for (let from = 0; from < rows; from += per) {
    const chunks = columns.map((column) => {
      const { dictionary, bytes } = chunkOf(column, column.values.slice(from, from + per));
      const start = at;
      parts.push(bytes);
      at += bytes.length;
      return struct({
        2: large(start),
        3: struct({
          ...{ 1: whole(column.type), 2: list([whole(PLAIN), whole(RLE)], 5) },
          ...{ 3: list([words(column.name)], 8), 4: whole(column.codec ?? 0) },
          ...{
            5: large(Math.min(per, rows - from)),
            6: large(bytes.length),
            7: large(bytes.length),
          },
          9: large(start + dictionary.length),
          11: dictionary.length > 0 ? large(start) : undefined,
        }),
        ...column.foot,
      });
    });
    groups.push(struct({ 1: list(chunks), 2: large(at), 3: large(Math.min(per, rows - from)) }));
  }
  const foot = struct({
    ...{
      1: whole(2),
      2: list([branch('schema', how.top ?? schema.length), ...schema]),
    },
    ...{ 3: large(rows), 4: list(groups), 6: words('made by hand') },
  })[1];
  return joined(...parts, foot, number32(foot.length, true), bytesOf('PAR1'));
};

export const int32 = (value: number): Bytes => number32(value, true);
export const int64 = (value: bigint): Bytes => {
  const out = new Uint8Array(8);
  new DataView(out.buffer).setBigInt64(0, value, true);
  return out;
};
export const double = (value: number): Bytes => {
  const out = new Uint8Array(8);
  new DataView(out.buffer).setFloat64(0, value, true);
  return out;
};

/** `10: 1`: which of its kinds the logical type is, and what that says of itself. */
export const meant = (nth: number, inside: Fields = {}): Fields => ({
  10: struct({ [nth]: struct(inside) }),
});

/** What was sold, with a list in each row that no table has room for. */
export const sales = (): Bytes => {
  const rows = Array.from({ length: 1200 }, (_, at) => at);
  const cities = ['Köln', 'Paris', 'Oslo', 'New York'];
  const columns: readonly Written[] = [
    { name: 'id', type: INT64, codec: SNAPPY, values: rows.map((at) => int64(BigInt(at + 1))) },
    {
      ...{ name: 'sold_at', type: INT64, codec: SNAPPY, isByWords: true },
      as: meant(8, { 1: flag(true), 2: struct({ 2: struct({}) }) }),
      values: rows.map((at) => int64(1_772_323_200_000_000n + BigInt(at * 3600) * 1_000_000n)),
    },
    {
      ...{ name: 'city', type: BINARY, codec: GZIP, isByWords: true, as: meant(1) },
      values: rows.map((at) => (at % 7 === 0 ? undefined : bytesOf(cities[at % 4] ?? ''))),
    },
    {
      ...{
        name: 'total',
        type: INT32,
        as: { 7: whole(2), 8: whole(9), ...meant(5, { 1: whole(2), 2: whole(9) }) },
      },
      values: rows.map((at) => int32(1999 + ((at * 37) % 5000))),
    },
    { name: 'share', type: DOUBLE, isSecond: true, values: rows.map((at) => double((at % 8) / 8)) },
    {
      name: 'is_new',
      type: BOOLEAN,
      values: rows.map((at) => Uint8Array.of(at % 3 === 0 ? 1 : 0)),
    },
    { name: 'tags', type: BINARY, values: rows.map(() => bytesOf('a')) },
  ];
  const tags = [
    branch('tags', 1, meant(3)),
    branch('list', 1, { 3: whole(2) }),
    leaf({ name: 'element', type: BINARY, as: meant(1) }),
  ];
  const schema = [...columns.slice(0, -1).map((column) => leaf(column)), ...tags];
  return parquetOf(columns, { per: 1000, schema, top: columns.length });
};
