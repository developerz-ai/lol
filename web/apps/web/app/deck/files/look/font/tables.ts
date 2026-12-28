// The tables of a font that say what it is: as they stand in a TrueType or OpenType file, unpacked one
// by one of WOFF, and all at once of WOFF2, in a browser that has Brotli.
// https://learn.microsoft.com/typography/opentype/spec/otff, https://www.w3.org/TR/WOFF/ and
// https://www.w3.org/TR/WOFF2/
import { because } from '../errors';
import type { Bytes } from '../source';
import { unpacked } from '../zip';

/** What each of them says is in `about.ts` and `letters.ts`. The outlines are read by the browser. */
const WANTED = ['OS/2', 'cmap', 'fvar', 'head', 'maxp', 'name'] as const;
export type Tag = (typeof WANTED)[number];

export interface Tables {
  /** As those who know it call it. */
  readonly called: 'TrueType' | 'OpenType' | 'WOFF' | 'WOFF2';
  readonly of: ReadonlyMap<Tag, DataView>;
  /** It has more of them: `packed` in a way this browser does not open, or `cut`. */
  readonly lost?: 'packed' | 'cut';
}

/** Real ones have some thirty. */
const MOST_TABLES = 256;
/** Unpacked; the letters of a font for all of Chinese need half a megabyte. */
const MOST_TABLE = 4 * 1024 * 1024;
/** All of a WOFF2, whose tables are packed as one. */
const MOST_INSIDE = 128 * 1024 * 1024;

const viewOf = (bytes: Bytes): DataView =>
  new DataView(bytes.buffer, bytes.byteOffset, bytes.byteLength);
const tagAt = (data: DataView, at: number): string =>
  String.fromCharCode(...[0, 1, 2, 3].map((byte) => data.getUint8(at + byte)));
const isWanted = (tag: string): tag is Tag => (WANTED as readonly string[]).includes(tag);

interface Row {
  readonly tag: string;
  readonly at: number;
  readonly length: number;
  /** Unpacked, where that is another number. */
  readonly full: number;
}

/** The list at the start of a file: `step` bytes for each table, and where in them the numbers are. */
const rowsOf = (data: DataView, first: number, step: number): readonly Row[] => {
  const isWoff = step === 20;
  const count = Math.min(data.getUint16(isWoff ? 12 : 4), MOST_TABLES);
  const rows = Math.min(count, Math.floor((data.byteLength - first) / step));
  return Array.from({ length: Math.max(0, rows) }, (_, nth) => {
    const at = first + nth * step;
    const length = data.getUint32(at + (isWoff ? 8 : 12));
    return {
      tag: tagAt(data, at),
      at: data.getUint32(at + (isWoff ? 4 : 8)),
      length,
      full: isWoff ? data.getUint32(at + 12) : length,
    };
  });
};

const readAll = async (
  called: Tables['called'],
  bytes: Bytes,
  rows: readonly Row[],
): Promise<Tables> => {
  const of = new Map<Tag, DataView>();
  let isCut = false;
  /** A list can name one a hundred times, and each is unpacked. */
  const tried = new Set<string>();
  for (const { tag, at, length, full } of rows) {
    if (!isWanted(tag) || tried.has(tag)) continue;
    tried.add(tag);
    const packed = bytes.subarray(at, at + length);
    const isHere = packed.length === length && length <= MOST_TABLE;
    const table = !isHere
      ? undefined
      : length === full
        ? packed
        : await unpacked(packed, 'deflate', MOST_TABLE).catch(() => undefined);
    if (table === undefined) isCut = true;
    else of.set(tag, viewOf(table));
  }
  return isCut ? { called, of, lost: 'cut' } : { called, of };
};

/** By the numbers of the spec, those that matter here. 63 is one whose name stands behind it. */
const KNOWN: Readonly<Record<number, string>> = {
  0: 'cmap',
  1: 'head',
  4: 'maxp',
  5: 'name',
  6: 'OS/2',
  10: 'glyf',
  11: 'loca',
  47: 'fvar',
};
const NAMED = 63;
const HEAD2 = 48;

/** The tables of a WOFF2 stand one behind the other in what is unpacked. */
const rows2 = (data: DataView): { readonly rows: readonly Row[]; readonly end: number } => {
  let at = HEAD2;
  /** Seven bits in each byte, and one that says whether there is another: five of them at most. */
  const number = (): number => {
    let value = 0;
    for (let byte = 0; byte < 5; byte += 1) {
      const next = data.getUint8(at);
      at += 1;
      value = value * 128 + (next & 127);
      if (next < 128) break;
    }
    return value;
  };
  let place = 0;
  const count = Math.min(data.getUint16(12), MOST_TABLES);
  const rows = Array.from({ length: count }, (): Row => {
    const flags = data.getUint8(at);
    at += 1;
    const known = flags & 63;
    const tag = known === NAMED ? tagAt(data, at) : (KNOWN[known] ?? '');
    if (known === NAMED) at += 4;
    let length = number();
    // Written in another way, which has its own length. For outlines a 3 says that they are not.
    const isOutline = tag === 'glyf' || tag === 'loca';
    if (flags >> 6 !== (isOutline ? 3 : 0)) length = number();
    place += length;
    return { tag, at: place - length, length, full: length };
  });
  return { rows, end: at };
};

const tables2 = async (bytes: Bytes): Promise<Tables> => {
  try {
    const { rows, end } = rows2(viewOf(bytes));
    const packed = bytes.subarray(end, end + viewOf(bytes).getUint32(20));
    // Chrome 161 has no Brotli for pages; Firefox has it since 147, Safari since 18.4.
    return await readAll('WOFF2', await unpacked(packed, 'brotli', MOST_INSIDE), rows);
  } catch {
    return { called: 'WOFF2', of: new Map(), lost: 'packed' };
  }
};

/** `broken` is none of these; a file with several fonts in it says so. */
export const tablesOf = async (bytes: Bytes): Promise<Tables> => {
  if (bytes.length < HEAD2) throw because('broken');
  const data = viewOf(bytes);
  const start = tagAt(data, 0);
  // Of a web font its second word is what it was made of.
  const isWeb = start === 'wOFF' || start === 'wOF2';
  if (start === 'ttcf' || (isWeb && tagAt(data, 4) === 'ttcf')) throw because('manyFonts');
  if (start === 'wOF2') return tables2(bytes);
  if (start === 'wOFF') return readAll('WOFF', bytes, rowsOf(data, 44, 20));
  if (start === '\0\x01\0\0' || start === 'true') {
    return readAll('TrueType', bytes, rowsOf(data, 12, 16));
  }
  if (start === 'OTTO') return readAll('OpenType', bytes, rowsOf(data, 12, 16));
  throw because('broken');
};
