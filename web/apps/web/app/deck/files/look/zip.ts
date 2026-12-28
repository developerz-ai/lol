// What is in a zip, and any part of it: read by the piece, so a large one is not loaded for its list.
// Word files, spreadsheets, jars and wheels are zips too. The browser unpacks, on a thread of its own.
import { because } from './errors';
import type { Bytes } from './source';

/** A file by its parts: one on a server, or one that is here already. */
export interface Parts {
  size(): Promise<number>;
  read(at: number, length: number): Promise<Bytes>;
}

export const here = (bytes: Bytes): Parts => ({
  size: async () => bytes.length,
  read: async (at, length) => bytes.subarray(at, at + length),
});

export interface Entry {
  readonly name: string;
  /** Unpacked, as the zip says; it may lie, so `unpack` counts. */
  readonly size: number;
  readonly packed: number;
  readonly method: number;
  /** With a password, whatever it is packed with. */
  readonly isLocked: boolean;
  /** Where its own head begins. */
  readonly at: number;
}

export interface Zip {
  readonly entries: readonly Entry[];
  /** There are more than are read. */
  readonly more: boolean;
  /** The list breaks off before its end: what comes after that nobody knows. */
  readonly isCut: boolean;
  unpack(entry: Entry, most: number): Promise<Bytes>;
}

const END = 0x06054b50;
const END_LENGTH = 22;
/** The remark a zip may end with. */
const MOST_REMARK = 65_535;
const END64_PLACE = 0x07064b50;
const END64_PLACE_LENGTH = 20;
const ENTRY = 0x02014b50;
const ENTRY_LENGTH = 46;
/** After the last of them, in one that is signed. */
const SIGNATURE = 0x05054b50;
const HEAD_LENGTH = 30;
/** Of the list of all entries. */
const MOST_LIST = 16 * 1024 * 1024;
const FULL32 = 0xffffffff;
const STORED = 0;
const DEFLATED = 8;

const view = (bytes: Bytes): DataView =>
  new DataView(bytes.buffer, bytes.byteOffset, bytes.byteLength);

interface List {
  readonly at: number;
  readonly length: number;
}

const listOf = async (source: Parts): Promise<List> => {
  const size = await source.size();
  // Before the last record of a large one stands where its numbers are.
  const from = Math.max(0, size - END64_PLACE_LENGTH - END_LENGTH - MOST_REMARK);
  const tail = await source.read(from, size - from);
  const data = view(tail);
  for (let end = tail.length - END_LENGTH; end >= 0; end -= 1) {
    // Its remark ends where the file does, and its list where it begins: a remark can hold the same
    // sign, or all of another zip.
    const remark = tail.length - end - END_LENGTH;
    if (data.getUint32(end, true) !== END || data.getUint16(end + 20, true) !== remark) continue;
    const [length, at] = [data.getUint32(end + 12, true), data.getUint32(end + 16, true)];
    if (at + length === from + end) return { at, length };
    const place = end - END64_PLACE_LENGTH;
    if (place < 0 || data.getUint32(place, true) !== END64_PLACE) continue;
    const large = view(await source.read(Number(data.getBigUint64(place + 8, true)), 56));
    return {
      length: Number(large.getBigUint64(40, true)),
      at: Number(large.getBigUint64(48, true)),
    };
  }
  throw because('broken');
};

/** What stands under this number in the extra fields of an entry. */
const fieldIn = (extra: Bytes, id: number): Bytes | undefined => {
  const data = view(extra);
  for (let at = 0; at + 4 <= extra.length; at += 4 + data.getUint16(at + 2, true)) {
    if (data.getUint16(at, true) === id) {
      return extra.subarray(at + 4, at + 4 + data.getUint16(at + 2, true));
    }
  }
  return undefined;
};

const LARGE = 1;
/** Of a large one the real numbers stand there, those that did not fit and no others. */
const large = (extra: Bytes, numbers: readonly number[]): readonly number[] => {
  const field = fieldIn(extra, LARGE);
  if (field === undefined) return numbers;
  const data = view(field);
  let next = 0;
  return numbers.map((number) => {
    if (number !== FULL32 || next + 8 > field.length) return number;
    next += 8;
    return Number(data.getBigUint64(next - 8, true));
  });
};

/** What a PC of 1981 had in place of the letters no English word has: from 128 on. */
const CP437 =
  'ÇüéâäàåçêëèïîìÄÅÉæÆôöòûùÿÖÜ¢£¥₧ƒáíóúñÑªº¿⌐¬½¼¡«»░▒▓│┤╡╢╖╕╣║╗╝╜╛┐' +
  '└┴┬├─┼╞╟╚╔╩╦╠═╬╧╨╤╥╙╘╒╓╫╪┘┌█▄▌▐▀αßΓπΣσµτΦΘΩδ∞φε∩≡±≥≤⌠⌡÷≈°∙·√ⁿ²■\u00a0';
const decoder = new TextDecoder();
const strict = new TextDecoder('utf-8', { fatal: true });
/** The same name in UTF-8, with the sum of the one it is of. */
const UNICODE_NAME = 0x7075;
const UTF8 = 1 << 11;

/** Many programs write UTF-8 and do not say so. What is none is in the letters a zip began with. */
const nameIn = (bytes: Bytes, flags: number, extra: Bytes): string => {
  if ((flags & UTF8) !== 0) return decoder.decode(bytes);
  const other = fieldIn(extra, UNICODE_NAME);
  // Of another name it is where a program has changed that one, and has not known of this.
  if (other !== undefined && other.length > 5 && other[0] === 1) {
    if (view(other).getUint32(1, true) === sumOf(bytes)) return decoder.decode(other.subarray(5));
  }
  try {
    return strict.decode(bytes);
  } catch {
    return Array.from(bytes, (byte) =>
      byte < 128 ? String.fromCharCode(byte) : (CP437[byte - 128] ?? ''),
    ).join('');
  }
};

/** `length` is what is said of the list; of a long one fewer bytes are there. */
const readList = (bytes: Bytes, length: number): Pick<Zip, 'entries' | 'isCut'> => {
  const data = view(bytes);
  const entries: Entry[] = [];
  let at = 0;
  while (at + ENTRY_LENGTH <= bytes.length && data.getUint32(at, true) === ENTRY) {
    const [name = 0, more = 0, remark = 0] = [28, 30, 32].map((field) =>
      data.getUint16(at + field, true),
    );
    const nameEnd = at + ENTRY_LENGTH + name;
    const next = nameEnd + more + remark;
    if (next > bytes.length) break;
    const extra = bytes.subarray(nameEnd, nameEnd + more);
    const flags = data.getUint16(at + 8, true);
    const [size = 0, packed = 0, head = 0] = large(
      extra,
      [24, 20, 42].map((field) => data.getUint32(at + field, true)),
    );
    entries.push({
      name: nameIn(bytes.subarray(at + ENTRY_LENGTH, nameEnd), flags, extra),
      size,
      packed,
      method: data.getUint16(at + 10, true),
      isLocked: (flags & 1) !== 0,
      at: head,
    });
    at = next;
  }
  const sign = at + 4 <= bytes.length ? data.getUint32(at, true) : ENTRY;
  // Of a long one the last that is there is a part of an entry.
  const isWhole = at === length || sign === SIGNATURE || (length > MOST_LIST && sign === ENTRY);
  return { entries, isCut: !isWhole };
};

/** What `packed` unpacks to; refused as soon as it is more than `most`, whatever was said of it. */
export const unpacked = async (
  packed: Bytes,
  format: CompressionFormat,
  most: number,
): Promise<Bytes> => {
  const stream = new Blob([packed]).stream().pipeThrough(new DecompressionStream(format));
  const pieces: Uint8Array[] = [];
  let length = 0;
  const reader = stream.getReader();
  for (;;) {
    const { done, value } = await reader.read();
    if (done) break;
    length += value.length;
    if (length > most) {
      await reader.cancel();
      throw because('tooBig', { most: `${Math.round(most / 1024 ** 2)} MB` });
    }
    pieces.push(value);
  }
  const out = new Uint8Array(length);
  let at = 0;
  for (const piece of pieces) {
    out.set(piece, at);
    at += piece.length;
  }
  return out;
};

export const openZip = async (source: Parts): Promise<Zip> => {
  const { at, length } = await listOf(source);
  const { entries, isCut } = readList(await source.read(at, Math.min(length, MOST_LIST)), length);
  if (length > 0 && entries.length === 0) throw because('broken');
  return {
    entries,
    more: length > MOST_LIST,
    isCut,
    unpack: async (entry, most) => {
      const head = view(await source.read(entry.at, HEAD_LENGTH));
      const start = entry.at + HEAD_LENGTH + head.getUint16(26, true) + head.getUint16(28, true);
      if (entry.packed > most) throw because('tooBig', { most: `${most / 1024 ** 2} MB` });
      const packed = await source.read(start, entry.packed);
      if (entry.method === STORED) return packed;
      if (entry.method !== DEFLATED) throw because('broken');
      return unpacked(packed, 'deflate-raw', most);
    },
  };
};

// With their sign, and by the index below: that is seven times as fast, and runs on the page's thread.
const SUMS = Int32Array.from({ length: 256 }, (_, byte) => {
  let sum = byte;
  for (let bit = 0; bit < 8; bit += 1) sum = sum & 1 ? (sum >>> 1) ^ 0xedb88320 : sum >>> 1;
  return sum;
});
/** CRC-32, as every zip has it of each file. */
const sumOf = (bytes: Uint8Array): number => {
  let sum = -1;
  for (let at = 0; at < bytes.length; at += 1) {
    sum = (sum >>> 8) ^ (SUMS[(sum ^ (bytes[at] ?? 0)) & 255] ?? 0);
  }
  return ~sum >>> 0;
};

/** A zip of these, packed by nothing: for a library that wants one, with everything counted. */
export const zipOf = (files: readonly (readonly [name: string, bytes: Uint8Array])[]): Bytes => {
  const encoder = new TextEncoder();
  const named = files.map(([name, bytes]) => ({ name: encoder.encode(name), bytes }));
  const heads = named.reduce(
    (sum, { name, bytes }) => sum + HEAD_LENGTH + name.length + bytes.length,
    0,
  );
  const list = named.reduce((sum, { name }) => sum + ENTRY_LENGTH + name.length, 0);
  const out = new Uint8Array(heads + list + END_LENGTH);
  const data = view(out);
  let [at, row] = [0, heads];
  for (const { name, bytes } of named) {
    const sum = sumOf(bytes);
    data.setUint32(at, 0x04034b50, true);
    data.setUint32(at + 14, sum, true);
    data.setUint32(at + 18, bytes.length, true);
    data.setUint32(at + 22, bytes.length, true);
    data.setUint16(at + 26, name.length, true);
    out.set(name, at + HEAD_LENGTH);
    out.set(bytes, at + HEAD_LENGTH + name.length);
    data.setUint32(row, ENTRY, true);
    data.setUint32(row + 16, sum, true);
    data.setUint32(row + 20, bytes.length, true);
    data.setUint32(row + 24, bytes.length, true);
    data.setUint16(row + 28, name.length, true);
    data.setUint32(row + 42, at, true);
    out.set(name, row + ENTRY_LENGTH);
    at += HEAD_LENGTH + name.length + bytes.length;
    row += ENTRY_LENGTH + name.length;
  }
  data.setUint32(row, END, true);
  data.setUint16(row + 8, named.length, true);
  data.setUint16(row + 10, named.length, true);
  data.setUint32(row + 12, list, true);
  data.setUint32(row + 16, heads, true);
  return out;
};
