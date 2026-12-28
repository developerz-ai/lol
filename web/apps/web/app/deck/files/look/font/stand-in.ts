// A font of one glyph, an empty box, for every letter there is. It stands behind the one that is shown:
// a letter which that one has not is a box, and not one of whatever font this device has. And it tells
// such a letter where the tables of a font cannot be read: only the box is as wide as the box.
// https://learn.microsoft.com/typography/opentype/spec/otff
import type { Bytes } from '../source';

/** By their names, each as its fields: how many bytes, and the number in them. */
type Fields = readonly (readonly [bytes: 1 | 2 | 4, value: number])[];
export type FontTables = Readonly<Record<string, Fields>>;

export const shorts = (...values: readonly number[]): Fields =>
  values.map((value) => [2, value] as const);
export const longs = (...values: readonly number[]): Fields =>
  values.map((value) => [4, value] as const);

const HEAD = 12;
const ROW = 16;

/** All numbers of a font begin with their largest byte. */
export const fontOf = (tables: FontTables): Bytes => {
  const named = Object.entries(tables).toSorted(([a], [b]) => (a < b ? -1 : 1));
  const sized = named.map(([tag, fields]) => ({
    tag,
    fields,
    length: fields.reduce((sum, [bytes]) => sum + bytes, 0),
  }));
  const first = HEAD + ROW * sized.length;
  const all = sized.reduce((sum, { length }) => sum + ((length + 3) & ~3), first);
  const data = new DataView(new ArrayBuffer(all));
  const step = Math.floor(Math.log2(sized.length));
  data.setUint32(0, 0x10000);
  data.setUint16(4, sized.length);
  data.setUint16(6, 2 ** step * ROW);
  data.setUint16(8, step);
  data.setUint16(10, (sized.length - 2 ** step) * ROW);
  let [row, at] = [HEAD, first];
  for (const { tag, fields, length } of sized) {
    let next = at;
    for (const [bytes, value] of fields) {
      if (bytes === 1) data.setUint8(next, value);
      else if (bytes === 2) data.setUint16(next, value);
      else data.setUint32(next, value);
      next += bytes;
    }
    const end = at + ((length + 3) & ~3);
    let sum = 0;
    for (let word = at; word < end; word += 4) sum = (sum + data.getUint32(word)) >>> 0;
    for (let letter = 0; letter < 4; letter += 1)
      data.setUint8(row + letter, tag.charCodeAt(letter));
    data.setUint32(row + 4, sum);
    data.setUint32(row + 8, at);
    data.setUint32(row + 12, length);
    row += ROW;
    at = end;
  }
  return new Uint8Array(data.buffer);
};

/** Both prime, so that no letter of another font is just as wide. */
const EM = 1021;
const WIDTH = 613;
const [LEFT, RIGHT, TOP, LINE] = [60, 553, 720, 40];
const [ASCENT, DESCENT] = [900, -200];

/** All but blanks, joiners and what picks a shape: those have no box when they are missing. */
const RUNS = [
  [0x21, 0x9f],
  [0xa1, 0x1fff],
  [0x2010, 0x2027],
  [0x2030, 0x205e],
  [0x2070, 0x2fff],
  [0x3001, 0xd7ff],
  [0xe000, 0xfdff],
  [0xfe10, 0xfefe],
  [0xff01, 0xdffff],
  [0xf0000, 0x10fffd],
] as const;

const NAME = [...'Box'].map((letter) => letter.charCodeAt(0));
/** Family, style, whole name, and the one for a printer: some systems open no font without. */
const NAMES = [1, 2, 4, 6];

const outline = (left: number, low: number, right: number, high: number) =>
  [
    [left, low],
    [left, high],
    [right, high],
    [right, low],
  ] as const;
/** The inner one runs the other way round, which makes it a hole. */
const CORNERS = [
  ...outline(LEFT, 0, RIGHT, TOP),
  ...outline(LEFT + LINE, LINE, RIGHT - LINE, TOP - LINE).toReversed(),
];
const steps = (axis: 0 | 1): readonly number[] =>
  CORNERS.map((corner, at) => corner[axis] - (CORNERS[at - 1]?.[axis] ?? 0));
const GLYPH: Fields = [
  ...shorts(2, LEFT, 0, RIGHT, TOP, 3, 7, 0),
  ...CORNERS.map(() => [1, 1] as const),
  ...shorts(...steps(0), ...steps(1)),
];

/** Its first glyph, for no letter, is empty. */
export const BOX: FontTables = {
  'OS/2': [
    ...shorts(4, WIDTH, 400, 5, 0, 650, 700, 0, 140, 650, 700, 0, 480, 49, 258, 0),
    ...shorts(0, 0, 0, 0, 0),
    ...longs(0, 0, 0, 0, 0x20202020),
    ...shorts(0x40, 0x21, 0xffff, ASCENT, DESCENT, 0, ASCENT, -DESCENT),
    ...longs(0, 0),
    ...shorts(500, 700, 0, 0x20, 1),
  ],
  cmap: [
    ...shorts(0, 1, 3, 10),
    ...longs(12),
    ...shorts(13, 0),
    ...longs(16 + 12 * RUNS.length, 0, RUNS.length),
    ...RUNS.flatMap(([from, to]) => longs(from, to, 1)),
  ],
  glyf: GLYPH,
  head: [
    ...longs(0x10000, 0x10000, 0, 0x5f0f3cf5),
    ...shorts(3, EM),
    ...longs(0, 0, 0, 0),
    ...shorts(LEFT, 0, RIGHT, TOP, 0, 8, 2, 0, 0),
  ],
  hhea: [
    ...longs(0x10000),
    ...shorts(ASCENT, DESCENT, 0, WIDTH, 0, WIDTH - RIGHT, RIGHT, 1, 0, 0, 0, 0, 0, 0, 0, 2),
  ],
  hmtx: shorts(WIDTH, 0, WIDTH, LEFT),
  loca: shorts(0, 0, GLYPH.reduce((sum, [bytes]) => sum + bytes, 0) / 2),
  maxp: [...longs(0x10000), ...shorts(2, 8, 2, 0, 0, 2, 0, 0, 0, 0, 0, 0, 0, 0)],
  name: [
    ...shorts(0, NAMES.length, 6 + 12 * NAMES.length),
    ...NAMES.flatMap((id) => shorts(3, 1, 0x409, id, 2 * NAME.length, 0)),
    ...shorts(...NAME),
  ],
  post: [...longs(0x30000, 0), ...shorts(-150, 50), ...longs(0, 0, 0, 0, 0)],
};
