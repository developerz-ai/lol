// The same tables out of each kind of file, and what is said of one that is damaged.
import { expect, test } from '@ultimat3/testing';
import { toldIn } from '../errors';
import { isIn, runsIn } from './letters';
import { BOX, fontOf } from './stand-in';
import { type Tables, tablesOf } from './tables';
import { aFont, cmap, fvar, map4, name, woff, woff2 } from './testing/made';

const font = aFont(27, {
  cmap: cmap([3, 1, map4([0x41, 0x5a, 1])]),
  fvar: fvar({ tag: 'wght', at: [100, 400, 900] }),
  // Long enough to be packed as two of the kinds do it.
  name: name({ id: 1, text: 'Shop Brand '.repeat(20) }),
});
const hex = ({ of }: Tables): Readonly<Record<string, string>> =>
  Object.fromEntries(
    [...of].map(([tag, { buffer, byteOffset, byteLength }]) => [
      tag,
      Buffer.from(buffer as ArrayBuffer, byteOffset, byteLength).toString('hex'),
    ]),
  );
const reason = async (bytes: Uint8Array<ArrayBuffer>): Promise<unknown> =>
  tablesOf(bytes).then(
    () => undefined,
    (error: unknown) => toldIn(error).reason,
  );
/** Another number at this place of it. */
const patched = (bytes: Uint8Array<ArrayBuffer>, at: number, value: number) => {
  const copy = bytes.slice();
  new DataView(copy.buffer).setUint32(at, value);
  return copy;
};
const placeOf = (bytes: Uint8Array, tag: string): number => Buffer.from(bytes).indexOf(tag);

test('what is no font is refused, and several in one file are told apart from damage', async () => {
  expect(await reason(new Uint8Array())).toBe('broken');
  expect(await reason(new Uint8Array(100))).toBe('broken');
  expect(await reason(new TextEncoder().encode('<!doctype html>'.repeat(10)))).toBe('broken');
  const TTCF = 0x74746366;
  expect(await reason(patched(font, 0, TTCF))).toBe('manyFonts');
  expect(await reason(patched(woff2(font), 4, TTCF))).toBe('manyFonts');
  // The second word of any other font is the number of its tables.
  expect(await reason(patched(font, 4, TTCF))).toBeUndefined();
});

test('the tables are the same, however they are packed', async () => {
  const plain = await tablesOf(font);
  expect([...plain.of.keys()]).toEqual(['OS/2', 'cmap', 'fvar', 'head', 'maxp', 'name']);
  expect([plain.called, plain.lost]).toEqual(['TrueType', undefined]);
  const [one, two] = [await tablesOf(woff(font)), await tablesOf(woff2(font))];
  // Outlines are written in another way in most of them, and all that comes after is moved by that.
  const three = await tablesOf(woff2(font, new Uint8Array(200)));
  for (const each of [one, two, three]) {
    expect(hex(each)).toEqual(hex(plain));
    expect(each.lost).toBeUndefined();
  }
  expect([one.called, two.called]).toEqual(['WOFF', 'WOFF2']);
  expect((await tablesOf(patched(font, 0, 0x74727565))).called).toBe('TrueType');
  expect((await tablesOf(patched(font, 0, 0x4f54544f))).called).toBe('OpenType');
});

test('a table that is not there in full is left out, and the others are read', async () => {
  const at = placeOf(font, 'name');
  for (const bad of [
    patched(font, at + 8, 0xfffffff0),
    patched(font, at + 12, font.length),
    patched(woff(font), placeOf(woff(font), 'name') + 4, 60),
  ]) {
    const { of, lost } = await tablesOf(bad);
    expect([of.has('name'), of.has('cmap'), lost]).toEqual([false, true, 'cut']);
  }
  // One that is larger than any real one is not looked into.
  const words = Array.from({ length: 1024 * 1024 + 1 }, () => [4, 0] as const);
  const large = aFont(2, { name: words });
  for (const each of [large, woff(large)]) {
    const { of, lost } = await tablesOf(each);
    expect([of.has('name'), of.has('cmap'), lost]).toEqual([false, true, 'cut']);
  }
  // The first of two by one name counts, also when it is not to be read.
  const twice = patched(patched(font, at, 0x636d6170), placeOf(font, 'cmap') + 12, font.length);
  expect((await tablesOf(twice)).of.has('cmap')).toBe(false);
  // It says it has more of them than there is room for.
  const many = patched(font, 4, 0xffff0000);
  expect((await tablesOf(many)).of.has('cmap')).toBe(true);
});

test('of a WOFF2 nothing is known that is damaged, or in a browser without Brotli', async () => {
  const packed = woff2(font);
  const nothing = { called: 'WOFF2', of: new Map(), lost: 'packed' } as const;
  expect(await tablesOf(patched(packed, packed.length - 8, 0))).toEqual(nothing);
  expect(await tablesOf(packed.slice(0, 50))).toEqual(nothing);
  const { DecompressionStream: real } = globalThis;
  globalThis.DecompressionStream = class {
    constructor(format: string) {
      throw new TypeError(`Unsupported compression format: '${format}'`);
    }
  } as never;
  try {
    expect(await tablesOf(packed)).toEqual(nothing);
  } finally {
    globalThis.DecompressionStream = real;
  }
});

test('the font of boxes has every letter one can see, and no blank or joiner', async () => {
  const { of, lost } = await tablesOf(fontOf(BOX));
  const table = of.get('cmap') ?? expect.unreachable('no letters');
  const runs = runsIn(table, 2) ?? expect.unreachable('no runs');
  expect(lost).toBeUndefined();
  const has = (sign: string): boolean => isIn(runs, sign.codePointAt(0) ?? 0);
  expect([...'Aжا漢가\ue000😀\u{10fffd}'].filter((sign) => !has(sign))).toEqual([]);
  expect([...' \u00a0\u2009\u200b\u200d\u2028\u3000\ufe0f\ufeff'].filter(has)).toEqual([]);
});
