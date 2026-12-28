// Which letters a font has: https://learn.microsoft.com/typography/opentype/spec/cmap. Of its tables
// those are read that browsers read, formats 4, 12 and 13. A table that points out of itself throws.

/** Code points from the first to the last, in order; no two of them touch. */
export type Runs = readonly (readonly [first: number, last: number])[];

const LAST_CODE = 0x10ffff;
/** Of those in two bytes. The one after it is none, and in some fonts it leads out of the table. */
const LAST_LETTER = 0xfffe;
/** The largest number of glyphs a font can say it has. */
const MOST_GLYPHS = 0xffff;

/** Runs are said from the smallest to the largest: what comes back to letters before is left out. */
class Reader {
  readonly runs: [number, number][] = [];
  next = 0;
  add(first: number, last: number): void {
    const from = Math.max(first, this.next);
    if (from > last) return;
    const before = this.runs.at(-1);
    if (before?.[1] === from - 1) before[1] = last;
    else this.runs.push([from, last]);
    this.next = last + 1;
  }
}

const format4 = (table: DataView, glyphs: number): Runs => {
  const reader = new Reader();
  const wide = table.getUint16(6) & ~1;
  const [ends, starts, shifts, places] = [14, 16 + wide, 16 + 2 * wide, 16 + 3 * wide];
  let next = 0;
  for (let at = 0; at < wide; at += 2) {
    const end = table.getUint16(ends + at);
    const start = table.getUint16(starts + at);
    const shift = table.getUint16(shifts + at);
    const place = table.getUint16(places + at);
    // Each code point is looked at once, whatever the runs say.
    for (let code = Math.max(start, next); code <= Math.min(end, LAST_LETTER); code += 1) {
      const said = place === 0 ? code : table.getUint16(places + at + place + 2 * (code - start));
      const glyph = place !== 0 && said === 0 ? 0 : (said + shift) & 0xffff;
      if (glyph > 0 && glyph < glyphs) reader.add(code, code);
    }
    next = Math.max(next, end + 1);
  }
  return reader.runs;
};

/** 12, and 13 where all of a run is one and the same glyph. */
const format12 = (table: DataView, glyphs: number, isSame: boolean): Runs => {
  const reader = new Reader();
  const count = table.getUint32(12);
  for (let nth = 0; nth < count; nth += 1) {
    const at = 16 + nth * 12;
    const [start, end, glyph] = [0, 4, 8].map((field) => table.getUint32(at + field));
    if (start === undefined || end === undefined || glyph === undefined) break;
    const last = Math.min(end, LAST_CODE, isSame ? LAST_CODE : start + glyphs - 1 - glyph);
    if (isSame && (glyph === 0 || glyph >= glyphs)) continue;
    // The first glyph stands for a letter that is not there.
    reader.add(glyph === 0 ? start + 1 : start, last);
  }
  return reader.runs;
};

/** The more a table can hold, the better. 0 for one that is not read. */
const rankOf = (platform: number, encoding: number, format: number): number => {
  if (platform !== 0 && platform !== 3) return 0;
  if (format === 12) return 4;
  if (format === 13) return 3;
  // A font of signs has its own, beside the one for letters if there is one.
  if (format === 4) return platform === 3 && encoding === 0 ? 1 : 2;
  return 0;
};

/** `undefined`: it has no table for them that is read here. */
export const runsIn = (cmap: DataView, glyphs = MOST_GLYPHS): Runs | undefined => {
  let [best, place] = [0, 0];
  const count = cmap.getUint16(2);
  for (let nth = 0; nth < count; nth += 1) {
    const at = 4 + nth * 8;
    const from = cmap.getUint32(at + 4);
    const rank = rankOf(cmap.getUint16(at), cmap.getUint16(at + 2), cmap.getUint16(from));
    if (rank > best) [best, place] = [rank, from];
  }
  if (best === 0) return undefined;
  // What stands behind it is of another one: a map that needs more than it says it has is damaged.
  const long = best > 2 ? cmap.getUint32(place + 4) : cmap.getUint16(place + 2);
  const here = Math.min(long, cmap.byteLength - place);
  const table = new DataView(cmap.buffer, cmap.byteOffset + place, here);
  return best > 2 ? format12(table, glyphs, best === 3) : format4(table, glyphs);
};

export const isIn = (runs: Runs, code: number): boolean => {
  let [low, high] = [0, runs.length - 1];
  while (low <= high) {
    const middle = (low + high) >> 1;
    const [first, last] = runs[middle] ?? [0, 0];
    if (code < first) high = middle - 1;
    else if (code > last) low = middle + 1;
    else return true;
  }
  return false;
};
