// The words of an SQL statement as SQLite tells them apart: https://www.sqlite.org/lang_keywords.html
// It goes from the first letter to the last once, whatever stands there.

export interface Word {
  /** `word` can be one of SQL; `name` was in quotes and is none; `text` is in the quotes of a text. */
  readonly is: 'word' | 'name' | 'text' | 'number' | 'bytes' | 'sign';
  /** Without its quotes. */
  readonly text: string;
  readonly from: number;
  readonly to: number;
}

/** For SQLite only the 26 have two forms: `É` and `é` are two names. */
export const upper = (text: string): string =>
  text.replace(/[a-z]+/g, (some) => some.toUpperCase());
export const lower = (text: string): string =>
  text.replace(/[A-Z]+/g, (some) => some.toLowerCase());

const LETTER = /[A-Za-z_\u0080-\uffff]/;
const DIGIT = /[0-9]/;
const IN_WORD = /[A-Za-z0-9_$\u0080-\uffff]/;
const BLANK = /[ \t\n\f\r]/;
const QUOTES: Readonly<Record<string, string>> = { '"': '"', '`': '`', "'": "'", '[': ']' };

/** Where the quoted text ends that begins at `from`, or -1. A quote in it is written twice. */
const afterQuote = (sql: string, from: number): number => {
  const quote = QUOTES[sql[from] ?? ''] ?? '';
  for (let at = sql.indexOf(quote, from + 1); at >= 0; at = sql.indexOf(quote, at + 2)) {
    if (quote === ']' || sql[at + 1] !== quote) return at + 1;
  }
  return -1;
};

/** Where the letters end that are all of these. */
const past = (sql: string, from: number, letters: RegExp): number => {
  let at = from;
  while (at < sql.length && letters.test(sql[at] ?? '')) at += 1;
  return at;
};

/** `1`, `1.5e-3`, `.5`, `0x1F`, `1_000`. */
const afterNumber = (sql: string, from: number): number => {
  let at = from;
  for (;;) {
    at = past(sql, at, /[A-Za-z0-9_.]/);
    const isPower = /[eE]/.test(sql[at - 1] ?? '') && !/^0x/i.test(sql.slice(from, from + 2));
    if (!isPower || !/[+-]/.test(sql[at] ?? '') || !DIGIT.test(sql[at + 1] ?? '')) return at;
    at += 1;
  }
};

/** `undefined`: a quote in it has no end. */
export const wordsIn = (sql: string): readonly Word[] | undefined => {
  const words: Word[] = [];
  let at = 0;
  const add = (is: Word['is'], to: number, text = sql.slice(at, to)): void => {
    words.push({ is, text, from: at, to });
    at = to;
  };
  while (at < sql.length) {
    const sign = sql[at] ?? '';
    const isBytes = /[xX]/.test(sign) && sql[at + 1] === "'";
    if (BLANK.test(sign)) at += 1;
    else if (sql.startsWith('--', at)) {
      const end = sql.indexOf('\n', at);
      at = end < 0 ? sql.length : end;
    } else if (sql.startsWith('/*', at)) {
      const end = sql.indexOf('*/', at + 2);
      at = end < 0 ? sql.length : end + 2;
    } else if (isBytes || sign in QUOTES) {
      const from = isBytes ? at + 1 : at;
      const end = afterQuote(sql, from);
      if (end < 0) return undefined;
      const quote = sql[from] ?? '';
      const text = sql.slice(from + 1, end - 1);
      const is = isBytes ? 'bytes' : quote === "'" ? 'text' : 'name';
      add(is, end, quote === '[' ? text : text.replaceAll(quote + quote, quote));
    } else if (LETTER.test(sign)) add('word', past(sql, at, IN_WORD));
    else if (DIGIT.test(sign) || (sign === '.' && DIGIT.test(sql[at + 1] ?? ''))) {
      add('number', afterNumber(sql, at));
    } else add('sign', at + 1);
  }
  return words;
};
