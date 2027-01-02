// What `files.sh` and `text-part.ts` do on a server with a text that is larger than what goes at once,
// for a server that is none.
import { MAX_FILE_BYTES } from '@web/protocol';
import { cutOf } from '../src/box/text-part';

const LINE_END = 10;

/** As much before this line as after it, as far as there is some. */
export const partNear = (all: Uint8Array, near: number | 'end'): ReturnType<typeof cutOf> => {
  let at = near === 'end' ? all.length : 0;
  for (let line = 1; line < Number(near) && at < all.length; line += 1) {
    const end = all.indexOf(LINE_END, at);
    at = end < 0 ? all.length : end + 1;
  }
  const size = all.length;
  const from = Math.max(0, Math.min(at - MAX_FILE_BYTES / 2, size - MAX_FILE_BYTES));
  const above = all.subarray(0, from).filter((byte) => byte === LINE_END).length;
  return cutOf(all.subarray(from, from + MAX_FILE_BYTES), { line: above + 1, from, size });
};
