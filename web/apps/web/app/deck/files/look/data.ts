// What an address holds that is itself the file: `data:image/png;base64,…`. `fetch` would read one just
// as the browser does, but this page may not ask for such an address. So it is read here, by the same
// two standards and in their order: https://url.spec.whatwg.org/#concept-basic-url-parser and then
// https://fetch.spec.whatwg.org/#data-url-processor
import type { Bytes } from './source';

const BLANK = 32;
/** From the first letter that is not one from `least` to the blank. */
const fromLetter = (text: string, least = 0): string => {
  let at = 0;
  while (text.charCodeAt(at) >= least && text.charCodeAt(at) <= BLANK) at += 1;
  return text.slice(at);
};
const toLetter = (text: string, least = 0): string => {
  let at = text.length;
  while (text.charCodeAt(at - 1) >= least && text.charCodeAt(at - 1) <= BLANK) at -= 1;
  return text.slice(0, at);
};
/** Tabs and line ends are no part of an address, wherever they stand. */
const joined = (text: string): string => text.replace(/[\t\n\r]+/g, '');

/** What is said of the data before it, `undefined` for any other address and for one without data. */
export const headOf = (address: string): string | undefined => {
  // Only as far as the data: they can be a hundred megabytes, and are not looked at to know the kind.
  const head = joined(fromLetter(address.slice(0, Math.max(0, address.indexOf(',')))));
  const said = /^data:([^#]*)$/i.exec(head)?.[1];
  return said === undefined ? undefined : fromLetter(toLetter(said, BLANK), BLANK);
};
const isBase64 = (head: string | undefined): boolean => /; *base64$/i.test(head ?? '');

/** `image/png`; `''` for one that does not say it, `undefined` for any other address. */
export const dataType = (address: string): string | undefined => {
  const type = headOf(address)?.split(';', 1)[0];
  return type === undefined ? undefined : toLetter(type, BLANK).toLowerCase();
};

/** What a browser draws and cannot be made to draw without an end. */
const PICTURES: ReadonlySet<string | undefined> = new Set(
  'png jpeg jpg gif webp avif bmp tiff x-icon vnd.microsoft.icon'
    .split(' ')
    .map((kind) => `image/${kind}`),
);
export const isPictureType = (type: string | undefined): boolean => PICTURES.has(type);
export const isPicture = (address: string): boolean => isPictureType(dataType(address));

const ESCAPE = 37; // %
const digitOf = (byte = 0): number => {
  if (byte >= 48 && byte <= 57) return byte - 48;
  const letter = byte | 32;
  return letter >= 97 && letter <= 102 ? letter - 87 : -1;
};

/** `%FF` is a byte, and so is a letter, or more than one. */
const bytesIn = (text: string): Bytes => {
  const all = new TextEncoder().encode(text);
  let length = 0;
  for (let at = 0; at < all.length; at += 1) {
    let byte = all[at] ?? 0;
    if (byte === ESCAPE) {
      const [high, low] = [digitOf(all[at + 1]), digitOf(all[at + 2])];
      if (high >= 0 && low >= 0) {
        byte = high * 16 + low;
        at += 2;
      }
    }
    all[length] = byte;
    length += 1;
  }
  return all.slice(0, length);
};

/** Throws at one that is broken. */
export const dataIn = (address: string): Bytes => {
  const [text = ''] = joined(toLetter(address.slice(address.indexOf(',') + 1))).split('#', 1);
  if (!isBase64(headOf(address))) return bytesIn(text);
  // As a rule nothing in it is escaped, and a large one is not gone through twice.
  const letters = atob(text.includes('%') ? new TextDecoder('latin1').decode(bytesIn(text)) : text);
  const bytes = new Uint8Array(letters.length);
  for (let at = 0; at < letters.length; at += 1) bytes[at] = letters.charCodeAt(at);
  return bytes;
};

/**
 * Whether every browser finds the same in it. Chrome keeps the tabs and line ends behind `data:`, which
 * the standard drops: they part a name in two there, or an escape. In base64 they say nothing to either.
 */
export const isAlike = (address: string): boolean => {
  const end = isBase64(headOf(address)) ? address.indexOf(',') : address.length;
  return !/[\t\n\r]/.test(toLetter(fromLetter(address.slice(0, end))));
};
