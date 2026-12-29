// Databases as SQLite writes them, and what SQLite itself reads from them.
import { Database } from 'bun:sqlite';
import { existsSync, mkdtempSync, readFileSync, rmSync } from 'node:fs';
import { tmpdir } from 'node:os';
import { join } from 'node:path';
import { expect } from '@ultimat3/testing';
import type { LookProps } from '../app/deck/files/look/contract';
import { realOf } from '../app/deck/files/look/database/cells';
import { sqliteBook } from '../app/deck/files/look/database/sqlite';
import { toldIn } from '../app/deck/files/look/errors';
import type { Book, Cell, Table } from '../app/deck/files/look/grid/book';
import { Lane } from '../app/deck/files/look/lane';
import { Source } from '../app/deck/files/look/source';
import { aStage } from '../app/deck/files/look/testing/file';
import { bytes as sizeOf } from '../app/deck/parts/format';
import { asSeen } from '../app/deck/parts/from-relay';

export const FILE = '/data/app.db';

/** A database in memory, as the file it would be. */
export const made = (...statements: readonly string[]): Uint8Array => {
  using db = new Database(':memory:');
  for (const statement of statements) db.run(statement);
  // Not as it comes: a part of a `Buffer` is no copy.
  return new Uint8Array(db.serialize());
};

/** One on a disk, as it is while somebody has it open. */
export class Live implements Disposable {
  readonly #folder = mkdtempSync(join(tmpdir(), 'look-sqlite-'));
  readonly #path = join(this.#folder, 'app.db');
  readonly db = new Database(this.#path);

  constructor(...statements: readonly string[]) {
    this.run('PRAGMA journal_mode = WAL', 'PRAGMA wal_autocheckpoint = 0', ...statements);
  }
  run(...statements: readonly string[]): void {
    for (const statement of statements) this.db.run(statement);
  }
  /** What stands on the disk now. */
  files(): Record<string, Uint8Array> {
    const there = ['', '-wal', '-journal'].filter((end) => existsSync(`${this.#path}${end}`));
    return Object.fromEntries(
      there.map((end) => [`${FILE}${end}`, readFileSync(`${this.#path}${end}`)]),
    );
  }
  [Symbol.dispose](): void {
    this.db.close();
    rmSync(this.#folder, { recursive: true });
  }
}

/** By what a relay answers, and not by the bytes alone. */
export const bookBy = async (path: string, read: LookProps['read']): Promise<Book> => {
  const { stage } = aStage(path, {});
  const { signal } = stage;
  // A clock that stands: how many parts are asked for does not hang on how busy the machine is.
  const lane = new Lane(() => 0);
  const source = new Source(path, { read, signal, lane, wait: async () => undefined });
  return sqliteBook({ ...stage, source });
};

export const reading = async (files: Uint8Array | Readonly<Record<string, Uint8Array>>) => {
  const { stage, asked } = aStage(FILE, files instanceof Uint8Array ? { [FILE]: files } : files);
  const book = await sqliteBook(stage);
  const open = async (name: string): Promise<Table> => {
    const leaf = book.find((one) => one.name === name);
    return leaf?.open() ?? expect.unreachable(`there is no table ${name}`);
  };
  return { book, asked, open, names: book.map(({ name }) => name) };
};

export const allOf = async (table: Table): Promise<readonly (readonly Cell[])[]> =>
  table.rows(0, table.size);

/** The words in the cells of a table, and nothing else of it. */
export const textsOf = async (table: Table): Promise<readonly (readonly string[])[]> =>
  (await allOf(table)).map((row) => row.map(({ text }) => text));

/** Why it is not shown. */
export const whyNot = async (work: Promise<unknown>): Promise<string | undefined> =>
  work.then(
    () => 'it is shown',
    (error: unknown) => {
      const { reason, problem } = toldIn(error);
      return problem?.code ?? reason;
    },
  );

const quoted = (name: string): string => `"${name.replaceAll('"', '""')}"`;

/** The rows of a table as SQLite reads them, in the words of the grid. */
export const bySqlite = (db: Database, table: string): readonly (readonly Cell[])[] => {
  const columns = db.query(`PRAGMA table_xinfo(${quoted(table)})`).all() as { name: string }[];
  const fields = columns.flatMap(({ name }) => {
    const own = quoted(name);
    return [
      `typeof(${own})`,
      `CASE typeof(${own}) WHEN 'integer' THEN CAST(${own} AS TEXT) WHEN 'blob' THEN hex(${own}) ELSE ${own} END`,
    ];
  });
  // Not from an index: that has the rows in another order.
  const rows = db.query(`SELECT ${fields.join(', ')} FROM ${quoted(table)} NOT INDEXED`).values();
  return rows.map((row) =>
    columns.map((_, at): Cell => {
      const [type, value] = [row[2 * at], row[2 * at + 1]];
      if (type === 'null') return { is: 'none', text: 'NULL' };
      if (type === 'integer') return { is: 'number', text: String(value) };
      if (type === 'real') return { is: 'number', text: realOf(Number(value)) };
      if (type === 'text') return { text: asSeen(String(value)) };
      const bytes = String(value).toLowerCase().match(/../g) ?? [];
      const text = [`${sizeOf('en', bytes.length)}:`, ...bytes.slice(0, 16)].join(' ');
      return { is: 'bytes', text, ...(bytes.length > 16 && { isCut: true }) };
    }),
  );
};

/** Each table of it, held against what SQLite reads from the same file. Answers how many there are. */
export const isAlike = async (
  files: Parameters<typeof reading>[0],
  db: Database,
  /** What is said over the first one. */
  note?: string,
): Promise<number> => {
  const { open, names } = await reading(files);
  const theirs = "SELECT name FROM sqlite_schema WHERE type = 'table' AND rootpage > 0";
  expect(names.toSorted()).toEqual(db.query(theirs).values().map(String).toSorted());
  for (const [at, name] of names.entries()) {
    const table = await open(name);
    expect(await allOf(table)).toEqual(bySqlite(db, name) as never);
    expect([table.more, table.note]).toEqual([false, at === 0 ? note : undefined]);
  }
  return names.length;
};

/** Numbers below what is asked for, the same in each run. */
export const random = (seed: number) => {
  let state = seed;
  return (below: number): number => {
    state = (Math.imul(state, 1_664_525) + 1_013_904_223) >>> 0;
    return Math.floor((state / 2 ** 32) * below);
  };
};

/** These letters in place of as many others, wherever they stand. */
export const exchanged = (bytes: Uint8Array, from: string, to: string): Uint8Array => {
  const text = Buffer.from(bytes).toString('latin1');
  expect(text).toContain(from);
  return Uint8Array.from(Buffer.from(text.replaceAll(from, to), 'latin1'));
};
