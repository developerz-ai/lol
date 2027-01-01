// What is shown of a text that is larger than what goes at once: bytes from the middle of it, without
// the lines that are cut there.
import type { TextPart } from '@web/protocol';

/** A cut line that is longer than this stays: where a whole file is one, nothing else would be there. */
const SHORT = 8 * 1024;
const LINE_END = 10;
/** What a line of Windows has before that. */
const RETURN = 13;

/** In UTF-8: a byte that goes on with a letter. */
const isInside = (byte: number | undefined): boolean =>
  byte !== undefined && (byte & 0xc0) === 0x80;

/** Where these bytes end, without a letter of which only the beginning is there. */
const endOfLetters = (bytes: Uint8Array): number => {
  let at = bytes.length - 1;
  while (at > 0 && isInside(bytes[at])) at -= 1;
  const first = bytes[at] ?? 0;
  const length = first >= 0xf0 ? 4 : first >= 0xe0 ? 3 : first >= 0xc0 ? 2 : 1;
  return at + length > bytes.length ? at : bytes.length;
};

/** `from` is where these bytes begin in the file, and `line` the number of the line that is in. */
export const cutOf = (
  all: Uint8Array,
  { line, from, size }: Omit<TextPart, 'to'>,
): { readonly bytes: Uint8Array; readonly part: TextPart } => {
  let begin = 0;
  let first = line;
  if (from > 0) {
    const cut = all.subarray(0, SHORT).indexOf(LINE_END);
    if (cut >= 0) {
      begin = cut + 1;
      first += 1;
    } else while (begin < 3 && isInside(all[begin])) begin += 1;
  }
  let end = all.length;
  if (from + end < size) {
    const last = all.lastIndexOf(LINE_END);
    // Without the end of that line: after it there would be one more, with nothing in it.
    end = last >= Math.max(begin, end - SHORT) ? last : endOfLetters(all);
    if (all[end - 1] === RETURN) end -= 1;
  }
  return {
    bytes: all.subarray(begin, end),
    part: { line: first, from: from + begin, to: from + end, size },
  };
};
