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
const SILENT = /^(?:style|script|button|noscript)$/;
/** Without them the table would be a part of what it is. A template is not seen, and can hold others. */
const SEEN =
  /^(?:img|image|svg|canvas|progress|meter|video|audio|iframe|object|embed|input|select|textarea|math|template)$/;
/** Two words with one of these between them are two. */
const APART = /^(?:br|hr|p|div|li|ul|ol|h\d|t[a-z]+|caption)$/;
const PART = /^t(?:head|body|foot)$/;
const ROW = /^t[rdh]$/;
/** Each ends the part that is open, and with it the row and the cell. */
const NEXT = /^(?:t(?:head|body|foot)|caption|col|colgroup)$/;
/** All of it: `<tbody-label>` is no `<tbody>`. */
const NAME = /<(\/?)([a-z][^\t\n\f\r />]*)/iy;
/**
 * The next attribute of a tag: its name, and its value in quotes or in none. A quote without a second
 * one goes to the end. Only these blanks part two of them: a hard one is a letter.
 */
const ATTRIBUTE =
  /[\t\n\f\r /]*([^\t\n\f\r />][^\t\n\f\r />=]*)(?:[\t\n\f\r ]*=[\t\n\f\r ]*(?:"([^"]*)"?|'([^']*)'?|([^\t\n\f\r >]*)))?/y;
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

/** Behind the tag whose attributes begin at `from`, and how large it says that its cell is. */
const restOf = (html: string, from: number): Pick<Field, 'across' | 'down'> & { end: number } => {
  const spans = new Map<string, number>();
  let last = from;
  ATTRIBUTE.lastIndex = from;
  for (let found = ATTRIBUTE.exec(html); found !== null; found = ATTRIBUTE.exec(html)) {
    last = ATTRIBUTE.lastIndex;
    const [, written = '', double, single, bare = ''] = found;
    const name = written.toLowerCase();
    // Of two with one name the first counts.
    if ((name !== 'colspan' && name !== 'rowspan') || spans.has(name)) continue;
    const many = Number.parseInt(said(double ?? single ?? bare), 10);
    // A cell over no rows is one down to the end of its part of the table.
    spans.set(name, name === 'rowspan' && many === 0 ? 0 : Math.max(1, many || 1));
  }
  const end = html.indexOf('>', last);
  return {
    end: end < 0 ? html.length : end + 1,
    across: spans.get('colspan') ?? 1,
    down: spans.get('rowspan') ?? 1,
  };
};

/** Whether it is worth to look for one. */
export const hasTable = (html: string): boolean => html.length <= MOST_HTML && /<table/i.test(html);

export const rowsIn = (html: string): Rows | undefined => {
  if (!hasTable(html)) return undefined;
  const rows: Field[][] = [];
  const beside: string[] = [];
  let tables = 0;
  let isInside = false;
  let field: (Omit<Field, 'text'> & { readonly parts: string[] }) | undefined;
  let fields = 0;
  let wide = 0;
  /** Whether a cell that comes now is of the last row, or begins one. */
  let isRow = false;
  /** The name of the part that is open. A row without one is in a body. */
  let open = '';
  const begin = (): void => {
    open ||= 'tbody';
    rows.push([]);
    fields += 1;
    wide = 0;
    isRow = true;
  };
  /** The first row of this part of the table: its head, its body or its foot. */
  let part = 0;
  /** A cell ends with its part at the latest, as in a browser: all are one part when they are drawn. */
  const endPart = (): void => {
    for (; part < rows.length; part += 1) {
      const left = rows.length - part;
      rows[part] = (rows[part] ?? []).map((one) => {
        const down = Math.min(one.down || left, left);
        fields += one.across * (down - 1);
        return { ...one, down };
      });
    }
    isRow = false;
    open = '';
  };
  /** Whether the table is still one that a page can hold. */
  const close = (): boolean => {
    if (field === undefined) return true;
    const { parts, isHead, across, down } = field;
    rows.at(-1)?.push({ text: said(parts.join('')), isHead, across, down });
    field = undefined;
    fields += across;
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
    const rest = restOf(html, NAME.lastIndex);
    at = rest.end;
    const isEnd = slash === '/';
    // Beside a table they do something with it; in one they are a part of it.
    if (SEEN.test(name) || (isInside && name === 'button')) return undefined;
    if (!isEnd && SILENT.test(name)) {
      const end = new RegExp(`</${name}(?=[\\t\\n\\f\\r />])`, 'gi');
      end.lastIndex = at;
      if (end.exec(html) === null) return undefined;
      at = restOf(html, end.lastIndex).end;
    } else if (name === 'table') {
      if (isEnd === isInside) isInside = !isEnd;
      else return undefined;
      if (!isEnd) tables += 1;
      if (!close() || tables > 1) return undefined;
      endPart();
    } else if (isInside && !isEnd && NEXT.test(name)) {
      if (!close()) return undefined;
      endPart();
      if (PART.test(name)) open = name;
    } else if (isInside && !isEnd && ROW.test(name)) {
      if (!close()) return undefined;
      if (name === 'tr' || !isRow) begin();
      if (name !== 'tr') {
        field = { parts: [], isHead: name === 'th', across: rest.across, down: rest.down };
      }
    } else if (isInside && (PART.test(name) || ROW.test(name))) {
      // The end of what is not open ends nothing: `</td>` in a `<th>`.
      const isOpen =
        name === 'tr' ? isRow : PART.test(name) ? name === open : field?.isHead === (name === 'th');
      if (!isOpen) continue;
      if (!close()) return undefined;
      if (name === 'tr') isRow = false;
      else if (PART.test(name)) endPart();
    } else if (APART.test(name)) (field?.parts ?? beside).push(' ');
  }
  const words = said(beside.join(''));
  /** So many rows from here on have a cell from above in them: one of these is there also when empty. */
  let covered = 0;
  const filled = rows.filter((row) => {
    const isThere = row.length > 0 || covered > 0;
    covered = Math.max(0, covered - 1, ...row.map(({ down }) => down - 1));
    return isThere;
  });
  if (isInside || filled.length === 0 || fields > MOST_FIELDS || words.length > MOST_WORDS) {
    return undefined;
  }
  return { rows: filled, words };
};
