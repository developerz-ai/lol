// A TrueType font of 45 letters, each of squares, five wide and seven high: small ones look like large
// ones. https://learn.microsoft.com/typography/opentype/spec/otff
import { type Bytes, bytesOf, joined } from './bytes';

/** The seven rows of each from the top, a digit to the base of 32 for the five squares of a row. */
const LETTERS: Readonly<Record<string, string>> = {
  ' ': '0000000',
  '!': '4444404',
  '&': 'cik8lid',
  "'": 'c480000',
  ',': '0000c48',
  '-': '000v000',
  '.': '00000cc',
  '0': 'ehjlphe',
  '1': '4c4444e',
  '2': 'eh1248v',
  '3': 'v2421he',
  '4': '26aiv22',
  '5': 'vgu11he',
  '6': '68guhhe',
  '7': 'v124888',
  '8': 'ehhehhe',
  '9': 'ehhf12c',
  ':': '0cc0cc0',
  '?': 'eh12404',
  A: 'ehhvhhh',
  B: 'uhhuhhu',
  C: 'ehggghe',
  D: 'uhhhhhu',
  E: 'vgguggv',
  F: 'vgguggg',
  G: 'ehgnhhf',
  H: 'hhhvhhh',
  I: 'e44444e',
  J: '72222ic',
  K: 'hikokih',
  L: 'ggggggv',
  M: 'hrllhhh',
  N: 'hhpljhh',
  O: 'ehhhhhe',
  P: 'uhhuggg',
  Q: 'ehhhlid',
  R: 'uhhukih',
  S: 'fgge11u',
  T: 'v444444',
  U: 'hhhhhhe',
  V: 'hhhhha4',
  W: 'hhhllla',
  X: 'hha4ahh',
  Y: 'hhha444',
  Z: 'v1248gv',
};
/** What stands for a letter that it has not: the first of every font. */
const NONE = 'vhhhhhv';

const EM = 1000;
const SQUARE = 120;
const WIDTH = 6 * SQUARE;
const HEIGHT = 7 * SQUARE;
const [ASCENT, DESCENT] = [960, -240];
/** 1 March 2026, in seconds since 1904. */
const MADE = 3_855_168_000;

/** Numbers as a font has them, the largest byte first: `[2, 7]` is a 7 in two bytes. */
const numbers = (...fields: readonly (readonly [bytes: 1 | 2 | 4, value: number])[]): Bytes => {
  const out = new Uint8Array(fields.reduce((sum, [bytes]) => sum + bytes, 0));
  const data = new DataView(out.buffer);
  let at = 0;
  for (const [bytes, value] of fields) {
    if (bytes === 1) data.setUint8(at, value);
    else if (bytes === 2) data.setUint16(at, value);
    else data.setUint32(at, value);
    at += bytes;
  }
  return out;
};
const shorts = (...values: readonly number[]): Bytes =>
  numbers(...values.map((value) => [2, value] as const));

const padded = (bytes: Bytes): Bytes => joined(bytes, new Uint8Array(-bytes.length & 3));

interface Box {
  readonly left: number;
  readonly right: number;
  readonly low: number;
  readonly high: number;
}

/** Squares that touch in a row are one box. */
const boxesOf = (rows: string): readonly Box[] =>
  [...rows].flatMap((digit, row) => {
    const squares = Number.parseInt(digit, 32).toString(2).padStart(5, '0');
    const high = HEIGHT - row * SQUARE;
    return [...squares.matchAll(/1+/g)].map(({ 0: run, index }) => ({
      left: index * SQUARE,
      right: (index + run.length) * SQUARE,
      low: high - SQUARE,
      high,
    }));
  });

const outline = (boxes: readonly Box[]): Bytes => {
  if (boxes.length === 0) return new Uint8Array();
  const corners = boxes.flatMap(({ left, right, low, high }) => [
    [left, low],
    [left, high],
    [right, high],
    [right, low],
  ]);
  /** Each as its way from the one before it. */
  const steps = (axis: 0 | 1): readonly number[] =>
    corners.map((corner, at) => (corner[axis] ?? 0) - (corners[at - 1]?.[axis] ?? 0));
  return padded(
    joined(
      shorts(
        boxes.length,
        Math.min(...boxes.map(({ left }) => left)),
        Math.min(...boxes.map(({ low }) => low)),
        Math.max(...boxes.map(({ right }) => right)),
        Math.max(...boxes.map(({ high }) => high)),
        ...boxes.map((_, at) => at * 4 + 3),
        0,
      ),
      new Uint8Array(corners.length).fill(1),
      shorts(...steps(0), ...steps(1)),
    ),
  );
};

/** Which letter is drawn for which sign, in runs of both: format 4. */
const mapOf = (signs: readonly string[]): Bytes => {
  const glyphs = signs.flatMap((sign, at) =>
    [...new Set([sign, sign.toLowerCase()])].map(
      (each) => [each.codePointAt(0) ?? 0, at + 1] as const,
    ),
  );
  const runs: { from: number; to: number; readonly shift: number }[] = [];
  for (const [code, glyph] of glyphs.sort(([a], [b]) => a - b)) {
    const last = runs.at(-1);
    if (last?.to === code - 1 && last.shift === glyph - code) last.to = code;
    else runs.push({ from: code, to: code, shift: glyph - code });
  }
  runs.push({ from: 0xffff, to: 0xffff, shift: 1 });
  const step = Math.floor(Math.log2(runs.length));
  const range = 2 ** step * 2;
  const table = shorts(
    ...[4, 16 + runs.length * 8, 0, runs.length * 2, range, step, runs.length * 2 - range],
    ...runs.map(({ to }) => to),
    0,
    ...runs.map(({ from }) => from),
    ...runs.map(({ shift }) => shift),
    ...runs.map(() => 0),
  );
  return joined(shorts(0, 1, 3, 1), numbers([4, 12]), table);
};

const FAMILY = 'Shop Brand';
/** By the numbers of the spec: 19 is what it wants to be shown with. */
const NAMES: readonly (readonly [is: number, text: string])[] = [
  [0, 'Made for a test. Free for all.'],
  [1, FAMILY],
  [2, 'Regular'],
  [3, 'Shop Brand 1.4'],
  [4, FAMILY],
  [5, 'Version 1.4'],
  [6, 'ShopBrand-Regular'],
  [19, 'Every parcel comes back once.'],
];

const names = (): Bytes => {
  const wide = (text: string): Bytes => shorts(...Array.from(text, (sign) => sign.charCodeAt(0)));
  let at = 0;
  const rows = NAMES.map(([is, text]) => {
    const row = shorts(3, 1, 0x409, is, text.length * 2, at);
    at += text.length * 2;
    return row;
  });
  return joined(
    shorts(0, rows.length, 6 + rows.length * 12),
    ...rows,
    ...NAMES.map(([, text]) => wide(text)),
  );
};

const sumOf = (bytes: Bytes): number => {
  const data = new DataView(bytes.buffer);
  let sum = 0;
  for (let at = 0; at < bytes.length; at += 4) sum = (sum + data.getUint32(at)) >>> 0;
  return sum;
};

export const ttf = (): Bytes => {
  const signs = Object.keys(LETTERS).sort();
  const shapes = [NONE, ...signs.map((sign) => LETTERS[sign] ?? NONE)].map(boxesOf);
  const outlines = shapes.map(outline);
  const places = [0];
  for (const { length } of outlines) places.push((places.at(-1) ?? 0) + length / 2);
  const most = Math.max(...shapes.map(({ length }) => length));
  const tables: readonly (readonly [tag: string, bytes: Bytes])[] = [
    [
      'OS/2',
      joined(
        shorts(4, WIDTH, 400, 5, 0, 650, 600, 0, 75, 650, 600, 0, 350, 50, 300, 0),
        new Uint8Array(10),
        numbers([4, 3], [4, 0], [4, 0], [4, 0]),
        bytesOf('SHOP'),
        shorts(0x40, 0x20, 0x7a, ASCENT, DESCENT, 0, ASCENT, -DESCENT),
        numbers([4, 1], [4, 0]),
        shorts(HEIGHT, HEIGHT, 0, 0x20, 0),
      ),
    ],
    ['cmap', mapOf(signs)],
    ['glyf', joined(...outlines)],
    [
      'head',
      joined(
        numbers([4, 0x10000], [4, 0x10000], [4, 0], [4, 0x5f0f3cf5], [2, 3], [2, EM]),
        numbers([4, 0], [4, MADE], [4, 0], [4, MADE]),
        shorts(0, 0, 5 * SQUARE, HEIGHT, 0, 8, 2, 0, 0),
      ),
    ],
    [
      'hhea',
      joined(
        numbers([4, 0x10000]),
        shorts(ASCENT, DESCENT, 0, WIDTH, 0, SQUARE, 5 * SQUARE, 1, 0, 0, 0, 0, 0, 0, 0),
        shorts(shapes.length),
      ),
    ],
    [
      'hmtx',
      shorts(
        ...shapes.flatMap((boxes) => [
          WIDTH,
          boxes.length === 0 ? 0 : Math.min(...boxes.map(({ left }) => left)),
        ]),
      ),
    ],
    ['loca', shorts(...places)],
    [
      'maxp',
      joined(
        numbers([4, 0x10000]),
        shorts(shapes.length, most * 4, most, 0, 0, 2, 0, 0, 0, 0, 0, 0, 0, 0),
      ),
    ],
    ['name', names()],
    [
      'post',
      numbers([4, 0x30000], [4, 0], [2, -150], [2, 60], [4, 1], [4, 0], [4, 0], [4, 0], [4, 0]),
    ],
  ];
  const step = Math.floor(Math.log2(tables.length));
  const range = 2 ** step * 16;
  let at = 12 + tables.length * 16;
  const list = tables.map(([tag, bytes]) => {
    const row = joined(
      bytesOf(tag),
      numbers([4, sumOf(padded(bytes))], [4, at], [4, bytes.length]),
    );
    at += padded(bytes).length;
    return row;
  });
  const font = joined(
    numbers([4, 0x10000]),
    shorts(tables.length, range, step, tables.length * 16 - range),
    ...list,
    ...tables.map(([, bytes]) => padded(bytes)),
  );
  const head = list.findIndex((_, nth) => tables[nth]?.[0] === 'head');
  const headAt = new DataView(font.buffer).getUint32(12 + head * 16 + 8);
  new DataView(font.buffer).setUint32(headAt + 8, 0xb1b0afba - sumOf(font));
  return font;
};
