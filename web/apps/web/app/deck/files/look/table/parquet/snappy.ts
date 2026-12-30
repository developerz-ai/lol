// Snappy: what was packed, and between it where some of it stands again.
// https://github.com/google/snappy/blob/main/format_description.txt
import { because } from '../../errors';
import type { Bytes } from '../../source';

/** `size`: how long it is unpacked, as the file around it says; any other length is refused. */
export const unsnapped = (packed: Bytes, size: number): Bytes => {
  const out = new Uint8Array(size);
  let [at, to] = [0, 0];
  const number = (bytes: number): number => {
    if (at + bytes > packed.length) throw because('broken');
    let value = 0;
    for (let nth = 0; nth < bytes; nth += 1) value += (packed[at + nth] ?? 0) * 256 ** nth;
    at += bytes;
    return value;
  };
  let said = 0;
  for (let place = 1, byte = 128; byte > 127; place *= 128) {
    if (place >= 2 ** 35) throw because('broken');
    byte = number(1);
    said += (byte & 127) * place;
  }
  if (said !== size) throw because('broken');
  while (at < packed.length) {
    const tag = number(1);
    const kind = tag & 3;
    let length = (tag >> 2) + 1;
    if (kind === 0) {
      // A long one says in the bytes behind it how long.
      if (length > 60) length = number(length - 60) + 1;
      if (at + length > packed.length || to + length > size) throw because('broken');
      out.set(packed.subarray(at, at + length), to);
      at += length;
      to += length;
      continue;
    }
    if (kind === 1) length = ((tag >> 2) & 7) + 4;
    const back = kind === 1 ? (tag >> 5) * 256 + number(1) : number(kind === 2 ? 2 : 4);
    if (back === 0 || back > to || to + length > size) throw because('broken');
    // Byte by byte: it can begin in what it adds itself.
    for (const end = to + length; to < end; to += 1) out[to] = out[to - back] ?? 0;
  }
  if (to !== size) throw because('broken');
  return out;
};
