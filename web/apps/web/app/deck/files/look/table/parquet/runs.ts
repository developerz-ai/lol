// Small numbers as a Parquet file writes many of them: one that stands often once, with how often, and
// others in as few bits as they need. https://parquet.apache.org/docs/file-format/data-pages/encodings/#RLE
import { because } from '../../errors';
import type { Bytes } from '../../source';

const MOST_BITS = 32;

/** The first `count` of them, each written in `bits`. */
export const numbersIn = (bytes: Bytes, bits: number, count: number): Uint32Array => {
  if (bits > MOST_BITS) throw because('broken');
  const out = new Uint32Array(count);
  let [at, done, empty] = [0, 0, 0];
  /** From this bit on so many, the lowest first. */
  const numberAt = (from: number, long: number): number => {
    let value = 0;
    for (let got = 0; got < long; ) {
      const within = (from + got) & 7;
      const byte = (bytes[(from + got) >>> 3] ?? 0) >> within;
      const take = Math.min(8 - within, long - got);
      value += (byte & ((1 << take) - 1)) * 2 ** got;
      got += take;
    }
    return value;
  };
  while (done < count) {
    let head = 0;
    for (let place = 1, byte = 128; byte > 127; place *= 128) {
      if (at >= bytes.length || place >= 2 ** 35) throw because('broken');
      byte = bytes[at] ?? 0;
      head += (byte & 127) * place;
      at += 1;
    }
    const isRun = head % 2 === 0;
    const many = isRun ? head / 2 : ((head - 1) / 2) * 8;
    const end = Math.min(count, done + many);
    const long = Math.ceil(((isRun ? 1 : end - done) * bits) / 8);
    if (many === 0) empty += 1;
    if (at + long > bytes.length || empty > count) throw because('broken');
    if (isRun) {
      // It is there in whole bytes, and so it can be more than any of the others.
      const value = numberAt(at * 8, long * 8);
      if (value >= 2 ** bits) throw because('broken');
      out.fill(value, done, end);
    } else {
      for (let nth = done; nth < end; nth += 1) {
        out[nth] = numberAt(at * 8 + (nth - done) * bits, bits);
      }
    }
    at += isRun ? long : (many / 8) * bits;
    done = end;
  }
  return out;
};
