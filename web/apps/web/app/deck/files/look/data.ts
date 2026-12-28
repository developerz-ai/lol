// What an address holds that is itself the file: `data:image/png;base64,…`. Read here and not asked
// for: the page may ask no such address. What kind it is of is said as a browser reads it, or one
// could be a drawing there and something else here.
import type { Bytes } from './source';

/** What stands before the data: a browser drops tabs and line ends from an address, wherever they are. */
const headOf = (address: string): string | undefined => {
  const comma = address.indexOf(',');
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
export const isPicture = (address: string): boolean => PICTURES.has(dataType(address));

/** A letter for each byte, whether it is written as `%FF`, as itself or in more than one of them. */
const unescaped = (text: string): string =>
  text
    .replace(/[^ -~]+/g, encodeURIComponent)
    .replace(/%([\da-f]{2})/gi, (_, byte: string) =>
      String.fromCharCode(Number.parseInt(byte, 16)),
    );

/** Throws at one that is broken. */
export const dataIn = (address: string): Bytes => {
  const [body = ''] = address.slice(address.indexOf(',') + 1).split('#', 1);
  const inside = unescaped(body.replace(/[\t\n\r]+/g, ''));
  const letters = /; *base64 *$/.test(headOf(address) ?? '') ? atob(inside) : inside;
  const bytes = new Uint8Array(letters.length);
  for (let at = 0; at < letters.length; at += 1) bytes[at] = letters.charCodeAt(at);
  return bytes;
};
