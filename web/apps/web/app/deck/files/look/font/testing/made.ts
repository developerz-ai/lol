// Small real fonts for the tests, put together by the byte: each glyph is a box, and the tables that are
// read say whatever a test wants them to. A browser opens them (tried in Chrome 161).
import { brotliCompressSync, deflateSync } from 'node:zlib';
import type { Bytes } from '../../source';
import { BOX, type FontTables, fontOf, longs, shorts } from '../stand-in';

type Fields = FontTables[string];

const lettersOf = (text: string): readonly number[] =>
  [...text].map((letter) => letter.charCodeAt(0));
const tagged = (tag: string): Fields => lettersOf(tag).map((letter) => [1, letter] as const);

/** A run of code points and the glyph of the first of them. */
export type Run = readonly [first: number, last: number, glyph: number];

/** The usual one for letters, with the run at its end that every one has. */
export const map4 = (...runs: readonly Run[]): Fields => {
  const all: readonly Run[] = [...runs, [0xffff, 0xffff, 0]];
  const most = 2 ** Math.floor(Math.log2(all.length)) * 2;
  return [
    ...shorts(4, 16 + all.length * 8, 0, all.length * 2, most, Math.log2(most) - 1),
    ...shorts(all.length * 2 - most, ...all.map(([, last]) => last), 0),
    ...shorts(...all.map(([first]) => first), ...all.map(([first, , glyph]) => glyph - first)),
    ...shorts(...all.map(() => 0)),
  ];
};

/** For all of Unicode; 13 is the one where each glyph stands for all of its run. */
export const map12 = (runs: readonly Run[], format: 12 | 13 = 12): Fields => [
  ...shorts(format, 0),
  ...longs(16 + 12 * runs.length, 0, runs.length),
  ...runs.flatMap((run) => longs(...run)),
];

const sizeOf = (fields: Fields): number => fields.reduce((sum, [bytes]) => sum + bytes, 0);

/** A map of letters, for a platform and one of its encodings. */
export type Placed = readonly [platform: number, encoding: number, map: Fields];

export const cmap = (...maps: readonly Placed[]): Fields => {
  let at = 4 + 8 * maps.length;
  const rows = maps.flatMap(([platform, encoding, map]) => {
    at += sizeOf(map);
    return [...shorts(platform, encoding), ...longs(at - sizeOf(map))];
  });
  return [...shorts(0, maps.length), ...rows, ...maps.flatMap(([, , map]) => map)];
};

export interface Said {
  readonly id: number;
  readonly text: string;
  /** Windows, and its English of America. */
  readonly platform?: number;
  readonly encoding?: number;
  readonly language?: number;
}

export const name = (...rows: readonly Said[]): Fields => {
  const texts = rows.map(
    ({ text, platform = 3 }): Fields =>
      platform === 1
        ? tagged(text)
        : shorts(...Array.from({ length: text.length }, (_, at) => text.charCodeAt(at))),
  );
  let at = 0;
  const list = rows.flatMap(({ id, platform = 3, encoding = 1, language = 0x409 }, nth) => {
    const length = sizeOf(texts[nth] ?? []);
    at += length;
    return shorts(platform, encoding, language, id, length, at - length);
  });
  return [...shorts(0, rows.length, 6 + 12 * rows.length), ...list, ...texts.flat()];
};

export interface MadeAxis {
  readonly tag: string;
  /** The least, the usual and the most. */
  readonly at: readonly [number, number, number];
  readonly id?: number;
  readonly isHidden?: boolean;
}

export const fvar = (...axes: readonly MadeAxis[]): Fields => [
  ...shorts(1, 0, 16, 2, axes.length, 20, 0, 4 + 4 * axes.length),
  ...axes.flatMap(({ tag, at, id = 0, isHidden = false }) => [
    ...tagged(tag),
    ...longs(...at.map((value) => value * 65536)),
    ...shorts(isHidden ? 1 : 0, id),
  ]),
];

/** With so many glyphs, the first of which stands for no letter. */
export const aFont = (glyphs: number, tables: FontTables): Bytes => {
  const glyf = BOX.glyf ?? [];
  const all = Array.from({ length: glyphs - 1 }, () => glyf);
  return fontOf({
    ...BOX,
    glyf: all.flat(),
    loca: shorts(0, ...Array.from({ length: glyphs }, (_, at) => (at * sizeOf(glyf)) / 2)),
    hmtx: [...(BOX.hmtx ?? []), ...all.slice(1).flatMap(() => BOX.hmtx?.slice(2) ?? [])],
    hhea: [...(BOX.hhea?.slice(0, -1) ?? []), ...shorts(glyphs)],
    maxp: [...longs(0x10000), ...shorts(glyphs, 8, 2, 0, 0, 2, 0, 0, 0, 0, 0, 0, 0, 0)],
    ...tables,
  });
};

interface Table {
  readonly tag: string;
  readonly bytes: Uint8Array;
}

const tablesIn = (font: Bytes): readonly Table[] => {
  const data = new DataView(font.buffer);
  return Array.from({ length: data.getUint16(4) }, (_, nth) => {
    const at = 12 + nth * 16;
    const from = data.getUint32(at + 8);
    return {
      tag: String.fromCharCode(...font.subarray(at, at + 4)),
      bytes: font.subarray(from, from + data.getUint32(at + 12)),
    };
  });
};

const bytesOf = (fields: Fields): Bytes => {
  const data = new DataView(new ArrayBuffer(sizeOf(fields)));
  let at = 0;
  for (const [bytes, value] of fields) {
    if (bytes === 1) data.setUint8(at, value);
    else if (bytes === 2) data.setUint16(at, value);
    else data.setUint32(at, value);
    at += bytes;
  }
  return new Uint8Array(data.buffer);
};
const joined = (parts: readonly Uint8Array[]): Bytes => new Uint8Array(Buffer.concat(parts));

/** The same font as WOFF 1; a table that gets no smaller is not packed. */
export const woff = (font: Bytes): Bytes => {
  const tables = tablesIn(font);
  let at = 44 + 20 * tables.length;
  const rows: Fields[] = [];
  const parts: Uint8Array[] = [];
  for (const { tag, bytes } of tables) {
    const tried = deflateSync(bytes);
    const packed = tried.length < bytes.length ? tried : bytes;
    rows.push([...tagged(tag), ...longs(at, packed.length, bytes.length, 0)]);
    parts.push(packed, new Uint8Array(-packed.length & 3));
    at += packed.length + (-packed.length & 3);
  }
  const head: Fields = [
    ...tagged('wOFF'),
    ...longs(0x10000, at),
    ...shorts(tables.length, 0),
    ...longs(font.length),
    ...shorts(1, 0),
    ...longs(0, 0, 0, 0, 0),
  ];
  return joined([bytesOf(head), ...rows.map(bytesOf), ...parts]);
};

/** Of the names with a number of their own, some; the others are written out. */
const NUMBERS: Readonly<Record<string, number>> = {
  cmap: 0,
  head: 1,
  maxp: 4,
  name: 5,
  glyf: 10,
  loca: 11,
};
const base128 = (value: number): Fields =>
  value < 128 ? [[1, value]] : [[1, (value >> 7) | 128] as const, [1, value & 127] as const];

/** The same as WOFF2. Its outlines are as they were, or `rewritten` to a few bytes that are none. */
export const woff2 = (font: Bytes, rewritten?: Uint8Array): Bytes => {
  const tables = tablesIn(font);
  const parts: Uint8Array[] = [];
  const rows = tables.map(({ tag, bytes }): Fields => {
    const number = NUMBERS[tag];
    const isOutline = tag === 'glyf' || tag === 'loca';
    const isOther = isOutline && rewritten !== undefined;
    const part = isOther ? rewritten : bytes;
    parts.push(part);
    return [
      [1, (number ?? 63) + (isOutline && !isOther ? 0xc0 : 0)],
      ...(number === undefined ? tagged(tag) : []),
      ...base128(bytes.length),
      ...(isOther ? base128(part.length) : []),
    ];
  });
  const packed = brotliCompressSync(joined(parts));
  const list = bytesOf(rows.flat());
  const length = 48 + list.length + packed.length;
  const head: Fields = [
    ...tagged('wOF2'),
    ...longs(0x10000, length + (-length & 3)),
    ...shorts(tables.length, 0),
    ...longs(font.length, packed.length),
    ...shorts(1, 0),
    ...longs(0, 0, 0, 0, 0),
  ];
  return joined([bytesOf(head), list, packed, new Uint8Array(-length & 3)]);
};

/** The bytes of one table, to be read by itself. */
export const view = (fields: Fields): DataView => new DataView(bytesOf(fields).buffer);
