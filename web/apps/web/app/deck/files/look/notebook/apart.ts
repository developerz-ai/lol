// What is no Markdown in the Markdown of a notebook: a formula between `$`, whose signs would be taken
// for its own, and a picture that stands there itself, as a megabyte of letters. Each is put aside
// under a sign that no text has, and put back into what was read.

const SIGN = '\ufdd0';
const ASIDE = /\ufdd0(\d+)\ufdd0/g;

/** Goes over no `$` and no backtick, so each is looked at once; and no formula has an empty line. */
const FORMULA = /(?:[^$`\\\n]|\\[^`\n]|\n(?![ \t]*\n))+/.source;
const APART = new RegExp(
  [
    // `\$` is no beginning.
    /\\[\s\S]/.source,
    `\\$\\$${FORMULA}\\$\\$`,
    // Not of `$5 and $10`.
    `\\$(?![\\s$])${FORMULA}(?<!\\s)\\$(?!\\d)`,
    /(?<=\]\()(?:attachment:|data:image\/)[^)\s]*/.source,
  ].join('|'),
  'gi',
);

/** Of an address that is no picture in the end, as in a piece of code: how it begins. */
const BEGINNING = 200;

export interface Apart {
  readonly text: string;
  /** In all that will be read as text: the text, and the formulas. */
  readonly letters: number;
  /** The same, with all in it that was put aside. */
  readonly back: <T>(read: T) => T;
}

export const apart = (written: string): Apart => {
  const aside: string[] = [];
  let letters = 0;
  const isAddress = (each: string): boolean => !each.startsWith('$');
  const text = written.replaceAll(SIGN, '').replace(APART, (each) => {
    if (each.startsWith('\\')) return each;
    aside.push(each);
    if (!isAddress(each)) letters += each.length;
    return `${SIGN}${aside.length - 1}${SIGN}`;
  });
  const put = (value: unknown, name: string): unknown => {
    if (typeof value === 'string') {
      return value.replace(ASIDE, (_, at: string) => {
        const each = aside[Number(at)] ?? '';
        if (name === 'src' || !isAddress(each) || each.length <= BEGINNING) return each;
        return `${each.slice(0, BEGINNING)}…`;
      });
    }
    if (Array.isArray(value)) return value.map((each) => put(each, ''));
    if (typeof value !== 'object' || value === null) return value;
    return Object.fromEntries(Object.entries(value).map(([key, each]) => [key, put(each, key)]));
  };
  const back = <T>(read: T): T => (aside.length === 0 ? read : (put(read, '') as T));
  return { text, letters: letters + text.length, back };
};
