// The table in the HTML that pandas and its like give. HTML is never handed to the browser: this goes
// over it once from its start to its end, and keeps the words of the cells. Whatever is more than one
// plain table is none, and the text that stands beside it is shown.
import { clean } from './clean';

export interface Field {
  readonly text: string;
  /** It is over a column, or beside a row. */
  readonly isHead: boolean;
  readonly across: number;
  readonly down: number;
}
export interface Rows {
  readonly rows: readonly (readonly Field[])[];
  /** Beside the table: `5 rows × 3 columns`. */
  readonly words: string;
}

/** Letters: one with a style for each of the most cells it may have. */
const MOST_HTML = 2_000_000;
/** Of the grid, each cell as large as it says it is: pandas cuts at 60 rows and 20 columns by itself. */
const MOST_FIELDS = 20_000;
/** In one row. A browser measures each column by itself, and a thousand of them take it a second. */
const MOST_ACROSS = 200;
/** Beside it stands how large it is. More than that is a page. */
const MOST_WORDS = 200;

/** Nobody reads what is in them. */
const SILENT = /^(?:style|script|button|noscript|template)$/;
/** Without them the table would be a part of what it is. */
const SEEN =
  /^(?:img|image|svg|canvas|progress|meter|video|audio|iframe|object|embed|input|select|textarea|math)$/;
/** Two words with one of these between them are two. */
const APART = /^(?:br|hr|p|div|li|ul|ol|h\d|t[a-z]+|caption)$/;
const NAME = /<(\/?)([a-z][a-z\d]*)/iy;
const SPAN = /\b(col|row)span\s*=\s*["']?(\d{1,5})/gi;
const SIGNS: Readonly<Record<string, string>> = {
  amp: '&',
  lt: '<',
  gt: '>',
  quot: '"',
  apos: "'",
  nbsp: ' ',
};

/** Its words. A sign that is not known stays as it is written; what is decoded is cleaned after that. */
const said = (html: string): string =>
  clean(
    html.replace(
      /&(?:#(\d{1,7})|#x([\da-f]{1,6})|([a-z]{2,4}));/gi,
      (all, ten?: string, sixteen?: string, name?: string) => {
        if (name !== undefined) return SIGNS[name] ?? all;
        const code = ten === undefined ? Number.parseInt(sixteen ?? '', 16) : Number(ten);
        return code > 0x10ffff ? all : String.fromCodePoint(code);
      },
    ),
  )
    .replace(/\s+/g, ' ')
    .trim();

/** Behind the `>` of the tag that begins at `from`; one in a value in quotes ends nothing. */
const afterTag = (html: string, from: number): number => {
  let quote = '';
  let last = '';
  for (let at = from; at < html.length; at += 1) {
    const sign = html[at] ?? '';
    if (quote !== '') {
      if (sign === quote) quote = '';
    } else if (last === '=' && (sign === '"' || sign === "'")) quote = sign;
    else if (sign === '>') return at + 1;
    if (sign.trim() !== '') last = sign;
  }
  return html.length;
};

/** Whether it is worth to look for one. */
export const hasTable = (html: string): boolean => html.length <= MOST_HTML && /<table/i.test(html);

export const rowsIn = (html: string): Rows | undefined => {
  if (!hasTable(html)) return undefined;
  const rows: Field[][] = [];
  const beside: string[] = [];
  let tables = 0;
  let isInside = false;
  let field:
    | { readonly parts: string[]; readonly tag: string; readonly isHead: boolean }
    | undefined;
  let fields = 0;
  let wide = 0;
  /** Whether the table is still one that a page can hold. */
  const close = (): boolean => {
    if (field === undefined) return true;
    const spans = { col: 1, row: 1 };
    for (const [, side = '', many] of field.tag.matchAll(SPAN)) {
      spans[side.toLowerCase() as 'col' | 'row'] = Math.max(1, Number(many));
    }
    const { col: across, row: down } = spans;
    rows.at(-1)?.push({ text: said(field.parts.join('')), isHead: field.isHead, across, down });
    field = undefined;
    fields += across * down;
    wide += across;
    return fields <= MOST_FIELDS && wide <= MOST_ACROSS;
  };
  for (let at = 0; at < html.length; ) {
    const tag = html.indexOf('<', at);
    const words = html.slice(at, tag < 0 ? html.length : tag);
    if (field !== undefined) field.parts.push(words);
    else beside.push(words);
    if (tag < 0) break;
    if (html.startsWith('<!--', tag)) {
      const end = html.indexOf('-->', tag);
      if (end < 0) return undefined;
      at = end + 3;
      continue;
    }
    NAME.lastIndex = tag;
    const [, slash, written = ''] = NAME.exec(html) ?? [];
    const name = written.toLowerCase();
    if (name === '') {
      // `a < b`: a browser reads it as a letter, too.
      (field?.parts ?? beside).push('<');
      at = tag + 1;
      continue;
    }
    at = afterTag(html, tag);
    const isEnd = slash === '/';
    // Beside a table they do something with it; in one they are a part of it.
    if (SEEN.test(name) || (isInside && name === 'button')) return undefined;
    if (!isEnd && SILENT.test(name)) {
      const end = new RegExp(`</${name}`, 'gi');
      end.lastIndex = at;
      const found = end.exec(html);
      if (found === null) return undefined;
      at = afterTag(html, found.index);
    } else if (name === 'table') {
      if (isEnd === isInside) isInside = !isEnd;
      else return undefined;
      if (!isEnd) tables += 1;
      if (!close() || tables > 1) return undefined;
    } else if (isInside && (name === 'tr' || name === 'td' || name === 'th')) {
      if (!close()) return undefined;
      if (name === 'tr' && !isEnd) {
        rows.push([]);
        fields += 1;
        wide = 0;
      } else if (!isEnd) {
        if (rows.length === 0) rows.push([]);
        field = { parts: [], tag: html.slice(tag, at), isHead: name === 'th' };
      }
    } else if (APART.test(name)) (field?.parts ?? beside).push(' ');
  }
  const words = said(beside.join(''));
  const filled = rows.filter((row) => row.length > 0);
  if (isInside || filled.length === 0 || words.length > MOST_WORDS) return undefined;
  return { rows: filled, words };
};
