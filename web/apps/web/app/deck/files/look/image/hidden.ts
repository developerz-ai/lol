// Whether some CSS of a drawing leads to something that cannot be seen in it: to a name that is handed
// on or spelled by numbers, or to a file in an address that is neither a picture nor a font.
import { isPictureType } from '../data';

/** A sheet on the net is not loaded for a picture; one that is written into its address is. */
const IMPORT = /@import(?!\s*(?:url\(\s*)?["']?https?:)/i;
/** Signs that no key has, in what is only words. */
const WORDS = /^\s*(?:content|font-family)\s*:[^(]*$/i;
const FONT = /^(?:font\/|application\/(?:x-)?font|application\/octet-stream$)/;
const BEFORE_NAME = ' \t\n\r\f/';

/** What a browser drops from an address is dropped here before. */
const holdsFile = (css: string): boolean => {
  for (const [, said = ''] of css.replace(/\s+/g, '').matchAll(/data:([^,;]*)/gi)) {
    const type = said.toLowerCase();
    if (!isPictureType(type) && !FONT.test(type)) return true;
  }
  return false;
};

/** `--a: url(#b)`, `mask: var(--a, url(#b))` and `m\61sk: url(#b)`, each between `;`, `{` and `}`. */
const isHandedOn = (css: string): boolean => {
  let from = 0;
  let [isSpelled, hasAddress, isHanded] = [false, false, false];
  for (let at = 0; at <= css.length; at += 1) {
    const sign = at === css.length ? ';' : css[at];
    if (sign === '\\') isSpelled = true;
    else if (sign === '(') {
      const word = css.slice(Math.max(from, at - 3), at).toLowerCase();
      if (word === 'url') hasAddress = true;
      else if (word === 'var') isHanded = true;
    } else if (sign === '-' && css[at - 1] === '-') {
      if (at - 1 === from || BEFORE_NAME.includes(css[at - 2] ?? ' ')) isHanded = true;
    } else if (sign === ';' || sign === '{' || sign === '}') {
      if (isSpelled ? !WORDS.test(css.slice(from, at)) : hasAddress && isHanded) return true;
      from = at + 1;
      [isSpelled, hasAddress, isHanded] = [false, false, false];
    }
  }
  return false;
};

export const isHidden = (css: string): boolean =>
  IMPORT.test(css) || holdsFile(css) || isHandedOn(css);
