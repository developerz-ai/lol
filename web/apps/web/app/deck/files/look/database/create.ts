// What the columns of a table are, from the statement it was made with: SQLite keeps that as it was
// written, and nothing else. https://www.sqlite.org/lang_createtable.html
import { MOST_COLUMNS, type Value } from './record';
import { lower, upper, type Word, wordsIn } from './words';

/** In letters: 2000 columns with a line each. */
export const MOST_SQL = 256 * 1024;

/** A piece of SQL that only SQLite can work out. */
export interface Sql {
  readonly sql: string;
}

export interface Column {
  readonly name: string;
  /** A whole number in it was written without its point. */
  readonly isReal: boolean;
  /** In rows that are older than the column. */
  readonly missing: Value | Sql;
  /** It is worked out each time, and stands in no row. */
  readonly made?: Sql;
}

export interface Created {
  readonly columns: readonly Column[];
  /** The one that is the number of the row, and is not in the row itself. */
  readonly key?: number;
  /** Its rows are in the order of its key, and have no number. */
  readonly isKeyed: boolean;
  /** The column of each value of a row. */
  readonly stored: readonly number[];
}

type Kind = 'text' | 'bytes' | 'whole' | 'real';
type Words = readonly Word[];

const isWord = (word: Word | undefined, ...texts: readonly string[]): boolean =>
  word?.is === 'word' && texts.includes(upper(word.text));
const isSign = (word: Word | undefined, sign: string): boolean =>
  word?.is === 'sign' && word.text === sign;
const isName = (word: Word | undefined): word is Word =>
  word?.is === 'word' || word?.is === 'name' || word?.is === 'text';

/** Those between the bracket at `from` and the one that closes it, or `undefined`. */
const bracketed = (words: Words, from: number): Words | undefined => {
  if (!isSign(words[from], '(')) return undefined;
  let deep = 0;
  for (let at = from; at < words.length; at += 1) {
    if (isSign(words[at], '(')) deep += 1;
    else if (isSign(words[at], ')')) deep -= 1;
    if (deep === 0) return words.slice(from + 1, at);
  }
  return undefined;
};

/** At the commas that are in no brackets. */
const parted = (words: Words): readonly Words[] => {
  const parts: Word[][] = [[]];
  let deep = 0;
  for (const word of words) {
    if (isSign(word, '(')) deep += 1;
    else if (isSign(word, ')')) deep -= 1;
    if (deep === 0 && isSign(word, ',')) parts.push([]);
    else parts.at(-1)?.push(word);
  }
  return parts;
};

/** https://www.sqlite.org/datatype3.html#determination_of_column_affinity */
const kindOf = (type: string): Kind => {
  if (/int/i.test(type)) return 'whole';
  if (/char|clob|text/i.test(type)) return 'text';
  if (type === '' || /blob/i.test(type)) return 'bytes';
  return /real|floa|doub/i.test(type) ? 'real' : 'whole';
};

const LARGEST = 2n ** 63n;
const fits = (value: bigint): boolean => value >= -LARGEST && value < LARGEST;
const wholeOf = (value: number): bigint | number =>
  Number.isInteger(value) && Math.abs(value) < Number(LARGEST) ? BigInt(value) : value;

/** A number, as a column of this kind keeps it. `text` is how it was written. */
const kept = (value: bigint | number, kind: Kind, text: string): Value => {
  // SQLite reads its digits before the sign: those of the least one are too many for it.
  if (kind === 'text') return typeof value === 'bigint' && value > -LARGEST ? String(value) : text;
  if (kind === 'real') return Number(value);
  return kind === 'whole' && typeof value === 'number' ? wholeOf(value) : value;
};

/** With the blanks around it that SQLite passes over; a browser knows more of them. */
const numberIn = (text: string): bigint | number | undefined => {
  if (/^[\t-\r ]*[+-]?0*\d{1,19}[\t-\r ]*$/.test(text))
    return fits(BigInt(text)) ? BigInt(text) : Number(text);
  return /^[\t-\r ]*[+-]?(?:\d+(?:\.\d*)?|\.\d+)(?:e[+-]?\d+)?[\t-\r ]*$/i.test(text)
    ? Number(text)
    : undefined;
};

const literalOf = (words: Words, kind: Kind, sql: string): Value | Sql => {
  const deep = words.findIndex((word) => !isSign(word, '('));
  const inner = words.slice(deep, words.length - deep);
  const isMinus = isSign(inner[0], '-');
  const [word, more] = isMinus || isSign(inner[0], '+') ? inner.slice(1) : inner;
  const unread = { sql: sql.slice(words[0]?.from ?? sql.length, words.at(-1)?.to) };
  if (word === undefined || more !== undefined) return unread;
  if (word.is === 'number') {
    const text = `${isMinus ? '-' : ''}${word.text.replaceAll('_', '')}`;
    if (/^-?0x0*[0-9a-f]{1,16}$/i.test(text)) {
      const said = BigInt.asIntN(64, BigInt(word.text.replaceAll('_', '')));
      const value = isMinus ? -said : said;
      return fits(value) ? kept(value, kind, String(value)) : unread;
    }
    const value = numberIn(text);
    return value === undefined ? unread : kept(value, kind, text);
  }
  if (inner[0] !== word) return unread;
  if (word.is === 'bytes')
    return Uint8Array.from(word.text.match(/../g) ?? [], (two) => Number.parseInt(two, 16));
  if (isWord(word, 'NULL')) return null;
  if (isWord(word, 'TRUE', 'FALSE')) return kept(isWord(word, 'TRUE') ? 1n : 0n, kind, '');
  const isAsked = isWord(word, 'CURRENT_TIME', 'CURRENT_DATE', 'CURRENT_TIMESTAMP');
  // A name is a text here, and in brackets a column.
  if (isAsked || (word.is !== 'text' && deep > 0)) return unread;
  const value = kind === 'whole' || kind === 'real' ? numberIn(word.text) : undefined;
  return value === undefined ? word.text : kept(value, kind, word.text);
};

interface Read extends Column {
  readonly isInteger: boolean;
  readonly collation: string;
  /** It was said to be the key of the table, sorted like this. */
  readonly order?: 'up' | 'down';
}

const RULES = [
  ...['CONSTRAINT', 'PRIMARY', 'NOT', 'NULL', 'UNIQUE', 'CHECK', 'DEFAULT', 'COLLATE'],
  ...['REFERENCES', 'AS'],
] as const;
const TABLE_RULES = ['CONSTRAINT', 'PRIMARY', 'UNIQUE', 'CHECK', 'FOREIGN'] as const;
const PLAIN = 'BINARY';

const columnOf = (words: Words, sql: string, isStrict: boolean): Read | undefined => {
  const [name, ...rest] = words;
  if (!isName(name)) return undefined;
  const end = rest.findIndex((word) => isWord(word, ...RULES));
  const type = end < 0 ? rest : rest.slice(0, end);
  const [only, more] = type;
  const isAlone = (name: string): boolean => more === undefined && upper(only?.text ?? '') === name;
  // SQLite looks for the letters in all of it, also in a remark between its words.
  const said = only === undefined ? '' : sql.slice(only.from, type.at(-1)?.to);
  const kind = isStrict && isAlone('ANY') ? 'bytes' : kindOf(said);
  let column: Read = {
    name: name.text,
    isReal: kind === 'real',
    missing: null,
    isInteger: isAlone('INTEGER'),
    collation: PLAIN,
  };
  for (let at = end < 0 ? rest.length : end; at < rest.length; at += 1) {
    const word = rest[at];
    if (isWord(word, 'PRIMARY')) {
      column = { ...column, order: isWord(rest[at + 2], 'DESC') ? 'down' : 'up' };
      continue;
    }
    if (isWord(word, 'COLLATE')) {
      column = { ...column, collation: upper(rest[at + 1]?.text ?? PLAIN) };
      continue;
    }
    // Whoever looks for its end goes on there, or brackets in brackets would take the square of them.
    const inside = bracketed(rest, at + 1);
    if (isWord(word, 'DEFAULT') && !isWord(rest[at - 1], 'SET')) {
      const isSigned = isSign(rest[at + 1], '-') || isSign(rest[at + 1], '+');
      const length = inside === undefined ? (isSigned ? 2 : 1) : inside.length + 2;
      column = { ...column, missing: literalOf(rest.slice(at + 1, at + 1 + length), kind, sql) };
      at += length;
    } else if (isWord(word, 'AS') && inside !== undefined) {
      const after = at + inside.length + 3;
      const made = { sql: sql.slice(word?.from, rest[after - 1]?.to) };
      if (!isWord(rest[after], 'STORED')) column = { ...column, made };
      at = after - 1;
    } else if (inside !== undefined) at += inside.length + 2;
  }
  return column;
};

interface Term {
  readonly at: number;
  readonly collation: string;
}

/** The columns of `PRIMARY KEY (…)`, where that stands on its own. */
const keyIn = (rules: Words, columns: readonly Read[]): readonly Term[] | undefined => {
  const from = rules.findIndex(
    (word, at) =>
      isWord(word, 'PRIMARY') && isWord(rules[at + 1], 'KEY') && isSign(rules[at + 2], '('),
  );
  if (from < 0) return undefined;
  const places = new Map(columns.map(({ name }, at) => [lower(name), at]));
  return parted(bracketed(rules, from + 2) ?? []).map(([name, ...rest]) => {
    const at = places.get(lower(name?.text ?? '')) ?? -1;
    const collate = rest.findIndex((word) => isWord(word, 'COLLATE'));
    const collation = collate < 0 ? columns[at]?.collation : rest[collate + 1]?.text;
    return { at, collation: upper(collation ?? PLAIN) };
  });
};

/** `undefined`: it cannot be read. */
export const createdBy = (sql: string): Created | undefined => {
  const words = sql.length > MOST_SQL ? undefined : wordsIn(sql);
  if (words === undefined || !isWord(words[0], 'CREATE')) return undefined;
  const from = words.findIndex((word) => isSign(word, '('));
  const inside = bracketed(words, from);
  if (inside === undefined) return undefined;
  const parts = parted(inside);
  const rule = parts.findIndex(([first]) => isWord(first, ...TABLE_RULES));
  const own = rule < 0 ? parts : parts.slice(0, rule);
  if (own.length === 0 || own.length > MOST_COLUMNS) return undefined;
  const after = words.slice(from + inside.length + 2);
  const isStrict = after.some((word) => isWord(word, 'STRICT'));
  const columns = own.flatMap((part) => columnOf(part, sql, isStrict) ?? []);
  if (columns.length < own.length) return undefined;

  const isKeyed = after.some(
    (word, at) => isWord(word, 'WITHOUT') && isWord(after[at + 1], 'ROWID'),
  );
  const alone = columns.findIndex(({ order }) => order !== undefined);
  const said = rule < 0 ? undefined : keyIn(parts.slice(rule).flat(), columns);
  const terms =
    said ?? (alone < 0 ? [] : [{ at: alone, collation: columns[alone]?.collation ?? PLAIN }]);
  const stands = columns.flatMap(({ made }, at) => (made === undefined ? [at] : []));
  if (!isKeyed) {
    const [term] = terms;
    const one = terms.length === 1 && term !== undefined ? columns[term.at] : undefined;
    const isKey = one?.isInteger === true && one.order !== 'down';
    return {
      columns,
      isKeyed,
      stored: stands,
      ...(isKey && term !== undefined && { key: term.at }),
    };
  }
  if (terms.length > MOST_COLUMNS) return undefined;
  // Twice in its key a column stands there once, unless it is sorted in two ways.
  const keys = terms.filter(
    ({ at, collation }, own) =>
      terms.findIndex((other) => other.at === at && other.collation === collation) === own,
  );
  if (keys.length === 0 || keys.some(({ at }) => at < 0)) return undefined;
  const first = keys.map(({ at }) => at);
  return { columns, isKeyed, stored: [...first, ...stands.filter((at) => !first.includes(at))] };
};
