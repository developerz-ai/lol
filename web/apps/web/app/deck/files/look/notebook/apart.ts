// What is no Markdown in the Markdown of a notebook: a formula between `$`, whose signs would be taken
// for its own, and a picture that stands there itself, as a megabyte of letters. Each is put aside
// under a sign that no text has, and put back into what was read. The pictures go first, by a search
// for where each ends: a pattern that goes over megabytes needs more stack than a browser has.
import { clean } from './clean';

const SIGN = '\ufdd0';
const ASIDE = /\ufdd0(\d+)\ufdd0/g;
/** Before the address of a picture, and all that can stand behind it. */
const LEAD = '](';
const PICTURE = /^(?:attachment:|data:image\/)/i;
const LEAD_MOST = 20;
const AFTER = /[)\s]/g;
/** What can begin a formula, or end one: `\$` cannot, and none has a backtick or an empty line in it. */
const STOPS = /\\[\s\S]|\$\$?|`|\n[ \t]*(?=\n)/g;
/** Of an address that is no picture in the end, as in a piece of code: how it begins. */
const BEGINNING = 200;

export interface Apart {
  readonly text: string;
  /** In all that will be read as text. */
  readonly letters: number;
  /** The same, with all in it that was put aside. */
  readonly back: <T>(read: T) => T;
}

type Put = (each: string) => string;

const withoutPictures = (text: string, put: Put): string => {
  const parts: string[] = [];
  let told = 0;
  for (let at = text.indexOf(LEAD); at >= 0; at = text.indexOf(LEAD, at)) {
    at += LEAD.length;
    if (!PICTURE.test(text.slice(at, at + LEAD_MOST))) continue;
    AFTER.lastIndex = at;
    const end = AFTER.exec(text)?.index ?? text.length;
    parts.push(text.slice(told, at), put(text.slice(at, end)));
    told = end;
    at = end;
  }
  return parts.join('') + text.slice(told);
};

const withoutFormulas = (text: string, put: Put): string => {
  const parts: string[] = [];
  let told = 0;
  let open: { readonly mark: string; readonly at: number } | undefined;
  for (const { 0: mark, index } of text.matchAll(STOPS)) {
    if (mark.startsWith('\\')) continue;
    if (!mark.startsWith('$')) {
      open = undefined;
      continue;
    }
    const end = index + mark.length;
    // No blank before the last one, and no digit after it: `$5 and $10` is none.
    const isEnd =
      open !== undefined &&
      open.mark === mark &&
      (mark === '$$' || !/^\s|^\S\d/.test(`${text[index - 1]}${text[end] ?? ''}`));
    if (open !== undefined && isEnd) {
      parts.push(text.slice(told, open.at), put(text.slice(open.at, end)));
      told = end;
      open = undefined;
    } else open = mark === '$$' || /\S/.test(text[end] ?? '') ? { mark, at: index } : undefined;
  }
  return parts.join('') + text.slice(told);
};

/** `undefined`: without its pictures it has more than `most` letters. */
export const apart = (written: string, most: number): Apart | undefined => {
  const aside: string[] = [];
  const put: Put = (each) => `${SIGN}${aside.push(each) - 1}${SIGN}`;
  const own = withoutPictures(written.replaceAll(SIGN, ''), put);
  if (own.length > most) return undefined;
  const pictures = aside.length;
  const read = clean(own);
  const letters = aside.reduce((sum, { length }) => sum + Math.min(BEGINNING, length), read.length);
  const text = withoutFormulas(read, put);
  const whole = (value: unknown, name: string): unknown => {
    if (typeof value === 'string') {
      return value.replace(ASIDE, (_, digits: string) => {
        const at = Number(digits);
        const each = aside[at] ?? '';
        if (at >= pictures || name === 'src') return each;
        return clean(each.slice(0, BEGINNING)) + (each.length > BEGINNING ? '…' : '');
      });
    }
    if (Array.isArray(value)) return value.map((each) => whole(each, ''));
    if (typeof value !== 'object' || value === null) return value;
    return Object.fromEntries(Object.entries(value).map(([key, each]) => [key, whole(each, key)]));
  };
  const back = <T>(from: T): T => (aside.length === 0 ? from : (whole(from, '') as T));
  return { text, letters, back };
};
