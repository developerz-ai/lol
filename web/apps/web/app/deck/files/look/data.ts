// What an address holds that is itself the file: `data:image/png;base64,…`. Read here and not asked
// for: the page may ask no such address. What kind it is of is said as a browser reads it, or one
// could be a drawing there and something else here.
import type { Bytes } from './source';

const MOST_HEAD = 1000;

/** What stands before the data: a browser drops tabs and line ends from an address, wherever they are. */
const headOf = (address: string): string | undefined => {
  const comma = address.indexOf(',');
  // No one needs that much to say what it is: it is taken for one that does not say it.
  if (comma > MOST_HEAD) return '';
  const head = address.slice(0, Math.max(0, comma));
  if (!URL.canParse(head)) return undefined;
  const { protocol, href } = new URL(head);
  return protocol === 'data:' ? href.slice(protocol.length).toLowerCase() : undefined;
};

/** `image/png`; `''` for one that does not say it, `undefined` for any other address. */
export const dataType = (address: string): string | undefined =>
  headOf(address)?.split(';', 1)[0]?.trim();

/** What a browser draws and cannot be made to draw without an end. */
const PICTURES: ReadonlySet<string | undefined> = new Set(
  'png jpeg jpg gif webp avif bmp tiff x-icon vnd.microsoft.icon'
    .split(' ')
    .map((kind) => `image/${kind}`),
);
export const isPictureType = (type: string | undefined): boolean => PICTURES.has(type);
export const isPicture = (address: string): boolean => isPictureType(dataType(address));

const [PLACE, ESCAPE] = [35, 37]; // # %
/** A browser drops them, see above. */
const isDropped = (byte: number | undefined): boolean => byte === 9 || byte === 10 || byte === 13;
const digitOf = (byte = 0): number => {
  if (byte >= 48 && byte <= 57) return byte - 48;
  const letter = byte | 32;
  return letter >= 97 && letter <= 102 ? letter - 87 : -1;
};

/** What is written after the comma: `%FF` is a byte, and so is a letter, or more than one. */
const bytesIn = (text: string): Bytes => {
  const all = new TextEncoder().encode(text);
  let length = 0;
  for (let at = 0; at < all.length && all[at] !== PLACE; at += 1) {
    if (isDropped(all[at])) continue;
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
  const body = bytesIn(address.slice(address.indexOf(',') + 1));
  if (!/; *base64 *$/.test(headOf(address) ?? '')) return body;
  const letters = atob(new TextDecoder('latin1').decode(body));
  const bytes = new Uint8Array(letters.length);
  for (let at = 0; at < letters.length; at += 1) bytes[at] = letters.charCodeAt(at);
  return bytes;
};
