// The drawing that an address holds in a drawing. It is counted from what is read here and drawn from
// what the browser reads: where the two can differ, one could be a few shapes and the other a billion.
import { dataIn, headOf, isAlike } from '../data';

const UTF_8 = /(?:charset|encoding)\s*=\s*(["']?)utf-8\1/gi;
/** Whether it names letters of another kind; in some, two bytes hide the end of a remark. */
const namesOther = (said: string): boolean => /charset|encoding/i.test(said.replace(UTF_8, ' '));

/** `''` for what a browser cannot read either, `undefined` for what it may read in another way. */
export const drawingIn = (address: string): string | undefined => {
  if (!isAlike(address) || namesOther(headOf(address) ?? '')) return undefined;
  let bytes: Uint8Array;
  try {
    bytes = dataIn(address);
  } catch {
    return '';
  }
  try {
    const text = new TextDecoder('utf-8', { fatal: true }).decode(bytes);
    const order = text.startsWith('<?xml') ? text.slice(0, text.indexOf('<', 1)) : '';
    return text.includes('\0') || namesOther(order) ? undefined : text;
  } catch {
    return undefined;
  }
};
