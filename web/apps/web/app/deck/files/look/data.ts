// What an address holds that is itself the file: `data:image/png;base64,…`. Read here and not asked
// for: the page may ask no such address.
import type { Bytes } from './source';

export const isData = (address: string): boolean => /^\s*data:/i.test(address);

export interface Data {
  /** `image/png`, as the address says. */
  readonly type: string;
  readonly bytes: Bytes;
}

/** A letter for each byte, whether it is written as `%FF`, as itself or in more than one of them. */
const unescaped = (text: string): string =>
  text
    .replace(/[^ -~]+/g, encodeURIComponent)
    .replace(/%([\da-f]{2})/gi, (_, byte: string) =>
      String.fromCharCode(Number.parseInt(byte, 16)),
    );

/** Throws at one that is broken. */
export const dataIn = (address: string): Data => {
  const comma = address.indexOf(',');
  const [type = '', ...said] = address.slice(address.indexOf(':') + 1, comma).split(';');
  const inside = unescaped(address.slice(comma + 1));
  const letters = said.at(-1)?.trim().toLowerCase() === 'base64' ? atob(inside) : inside;
  const bytes = new Uint8Array(letters.length);
  for (let at = 0; at < letters.length; at += 1) bytes[at] = letters.charCodeAt(at);
  return { type: type.trim(), bytes };
};
