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
  /** Where its own head begins. */
  readonly at: number;
}

export interface Zip {
  readonly entries: readonly Entry[];
  /** There are more than are read. */
  readonly more: boolean;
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
  const from = Math.max(0, size - END_LENGTH - MOST_REMARK);
  const tail = await source.read(from, size - from);
  const data = view(tail);
  let end = tail.length - END_LENGTH;
  // Its remark ends where the file does: a remark can hold the same sign.
  const isEnd = (at: number): boolean =>
    data.getUint32(at, true) === END &&
    data.getUint16(at + 20, true) === tail.length - at - END_LENGTH;
  while (end >= 0 && !isEnd(end)) end -= 1;
  if (end < 0) throw because('broken');
  const [length, at] = [data.getUint32(end + 12, true), data.getUint32(end + 16, true)];
  const place = end - END64_PLACE_LENGTH;
  const isLarge = at === FULL32 || length === FULL32;
  if (!isLarge || place < 0 || data.getUint32(place, true) !== END64_PLACE) return { at, length };
  const large = view(await source.read(Number(data.getBigUint64(place + 8, true)), 56));
  return {
    length: Number(large.getBigUint64(40, true)),
    at: Number(large.getBigUint64(48, true)),
  };
};

/** Of a large one the real numbers stand in the extra fields, those that did not fit and no others. */
const large = (extra: DataView, numbers: readonly number[]): readonly number[] => {
  for (let at = 0; at + 4 <= extra.byteLength; at += 4 + extra.getUint16(at + 2, true)) {
    if (extra.getUint16(at, true) !== 1) continue;
    let next = at + 4;
    return numbers.map((number) => {
      if (number !== FULL32 || next + 8 > extra.byteLength) return number;
      next += 8;
      return Number(extra.getBigUint64(next - 8, true));
    });
  }
  return numbers;
};

const readList = (bytes: Bytes): readonly Entry[] => {
  const data = view(bytes);
  const decoder = new TextDecoder();
  const entries: Entry[] = [];
  for (let at = 0; at + ENTRY_LENGTH <= bytes.length && data.getUint32(at, true) === ENTRY; ) {
    const [name, extra, remark] = [28, 30, 32].map((field) => data.getUint16(at + field, true));
    const nameEnd = at + ENTRY_LENGTH + (name ?? 0);
    const next = nameEnd + (extra ?? 0) + (remark ?? 0);
    if (next > bytes.length) break; // the list was cut here
    const [size = 0, packed = 0, head = 0] = large(
      new DataView(bytes.buffer, bytes.byteOffset + nameEnd, extra ?? 0),
      [24, 20, 42].map((field) => data.getUint32(at + field, true)),
    );
    entries.push({
      name: decoder.decode(bytes.subarray(at + ENTRY_LENGTH, nameEnd)),
      size,
      packed,
      method: data.getUint16(at + 10, true),
      at: head,
    });
    at = next;
  }
  return entries;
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
  const entries = readList(await source.read(at, Math.min(length, MOST_LIST)));
  if (length > 0 && entries.length === 0) throw because('broken');
  return {
    entries,
    more: length > MOST_LIST,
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

/**
 * A zip of these, packed by nothing: for a library that wants one, with everything counted. Without
 * checksums, which that library does not look at: it never leaves the page.
 */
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
    data.setUint32(at, 0x04034b50, true);
    data.setUint32(at + 18, bytes.length, true);
    data.setUint32(at + 22, bytes.length, true);
    data.setUint16(at + 26, name.length, true);
    out.set(name, at + HEAD_LENGTH);
    out.set(bytes, at + HEAD_LENGTH + name.length);
    data.setUint32(row, ENTRY, true);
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
