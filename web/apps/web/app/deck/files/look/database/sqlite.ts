// A SQLite file, read by the page: https://www.sqlite.org/fileformat2.html
// Its own first table says which others there are, and where each begins.
import { decimal } from '../../../parts/format';
import { asSeen } from '../../../parts/from-relay';
import { because } from '../errors';
import type { Book, Leaf } from '../grid/book';
import type { Stage } from '../viewer';
import { createdBy, MOST_SQL } from './create';
import { type Pages, pagesOf } from './pages';
import { type Field, type Row, recordsOf } from './record';
import { tableOf } from './table';
import { rowsOf } from './tree';

/** Tables, and indexes and triggers as well: they stand among each other. */
const MOST_NAMED = 20_000;
const STEP = 500;
/** Of a name. All of what stands before the statement of a table fits into the rest. */
const NAMES = { text: 1000, row: 8 * 1024 };
const STATEMENT = { text: MOST_SQL, row: MOST_SQL + NAMES.row };
/** What stands where in a row of it. */
const [TYPE, NAME, ROOT, SQL] = [0, 1, 3, 4];

/** Tables that an index of FTS or R*Tree keeps for itself: `docs_content` of `docs`. */
const OWN = /_(?:content|data|idx|docsize|config|segments|segdir|stat|node|rowid|parent)$/;

interface Named {
  readonly name: string;
  /** Its first page; 0 for one that a program works out. `undefined`: too much stands before it. */
  readonly root: number | undefined;
  /** Its row in the first table. */
  readonly at: number;
}

const fieldIn = ({ fields }: Row, at: number): Field | undefined => {
  const field = fields[at];
  return field === 'far' ? undefined : field;
};

const rootIn = (row: Row): number | undefined => {
  const field = fieldIn(row, ROOT);
  return field && (typeof field.value === 'bigint' ? Number(field.value) : 0);
};

const tablesIn = async (pages: Pages) => {
  const schema = await rowsOf(pages, 1);
  if (schema.more || schema.size > MOST_NAMED) throw because('tooLong');
  const tables: Named[] = [];
  let views = 0;
  for (let from = 0; from < schema.size; from += STEP) {
    const some = await schema.read(from, Math.min(schema.size, from + STEP));
    for (const [at, row] of (await recordsOf(pages, some, NAMES)).entries()) {
      const [type, name] = [TYPE, NAME].map((place) => fieldIn(row, place)?.value);
      if (type === 'view') views += 1;
      if (type !== 'table' || typeof name !== 'string') continue;
      tables.push({ name, root: rootIn(row), at: from + at });
    }
  }
  const madeBy = async (at: number): Promise<{ readonly root: number; readonly sql: string }> => {
    const [row] = await recordsOf(pages, await schema.read(at, at + 1), STATEMENT);
    const root = row && rootIn(row);
    if (row === undefined || root === undefined) throw because('tooLong');
    const { value, isCut } = fieldIn(row, SQL) ?? {};
    // A part of one could still be read, and as something else.
    return { root, sql: typeof value === 'string' && isCut === false ? value : '' };
  };
  return { tables, views, madeBy };
};

/** What is in the file by its name only. */
const absent = (t: Stage['t'], views: number, virtual: number): string | undefined => {
  const many = (count: number) => ({ count, many: decimal(t.locale, count, 0) });
  const all = [
    ...(views > 0 ? [t('look.database.views', many(views))] : []),
    ...(virtual > 0 ? [t('look.database.virtual', many(virtual))] : []),
  ];
  const what = new Intl.ListFormat(t.locale).format(all);
  return all.length === 0 ? undefined : t('look.database.absent', { what });
};

/** Those somebody made come first, then what SQLite and its indexes keep for themselves. */
const sorted = (tables: readonly Named[]): readonly Named[] => {
  const virtual = new Set(tables.filter(({ root }) => root === 0).map(({ name }) => name));
  const isOwn = ({ name }: Named): boolean =>
    name.startsWith('sqlite_') || (OWN.test(name) && virtual.has(name.replace(OWN, '')));
  const others = tables.filter(({ root }) => root !== 0);
  return [...others.filter((one) => !isOwn(one)), ...others.filter(isOwn)];
};

export const sqliteBook = async (stage: Stage): Promise<Book> => {
  const { t, source } = stage;
  const pages = await pagesOf(stage);
  const { tables, views, madeBy } = await tablesIn(pages);
  const without = absent(t, views, tables.filter(({ root }) => root === 0).length);
  /** What was left out is said once: over the table that is open at the start. */
  const noteOf = (at: number): string | undefined =>
    [pages.note, at === 0 ? without : undefined].filter(Boolean).join(' ') || undefined;
  const book = sorted(tables).map(
    ({ name, at }, own): Leaf => ({
      name: asSeen(name),
      open: async () => {
        const { root, sql } = await madeBy(at);
        return tableOf({ t, pages, root, note: noteOf(own) }, createdBy(sql));
      },
    }),
  );
  const note = noteOf(0);
  if (book.length > 0 || note === undefined) return book;
  // There is something that is not to be seen here, and the sentence is all that is known of it.
  const rows = async () => [];
  return [
    { name: source.name, open: async () => ({ columns: [], size: 0, more: true, note, rows }) },
  ];
};
