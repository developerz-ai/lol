// Tables of all shapes, each written by SQLite and read twice: by it, and by the page.
import { Database } from 'bun:sqlite';
import { expect, test } from '@ultimat3/testing';
import { allOf, bySqlite, made, random, reading } from '../../../../../test/database-file';

const NAMES = [
  'a',
  'B',
  'sel ect',
  'a,b',
  'a"b',
  'x(y',
  "it's",
  'é',
  'primary',
  '--',
  '/*',
  'tab\tb',
  '`',
];
const TYPES = [
  '',
  'INTEGER',
  'INT',
  'TEXT',
  'REAL',
  'BLOB',
  'NUMERIC',
  'VARCHAR(20)',
  'DECIMAL(10, 2)',
];
const RULES = [
  '',
  'NOT NULL',
  'CHECK (1, 2)',
  'UNIQUE',
  'COLLATE NOCASE',
  'REFERENCES o (a) ON DELETE SET DEFAULT',
  '/* , ( */',
];
const quoted = (name: string, how: number): string => {
  if (how === 0 && !name.includes('`')) return `\`${name}\``;
  if (how === 1 && !name.includes(']')) return `[${name}]`;
  return `"${name.replaceAll('"', '""')}"`;
};

/** A table nobody thought of, with its rows, in a file SQLite wrote. */
const anyTable = (seed: number): { readonly bytes: Uint8Array; readonly sql: string } => {
  const next = random(seed);
  const pick = <T>(all: readonly T[]): T => all[next(all.length)] as T;
  const value = (): string => {
    const whole = String((BigInt(next(2 ** 32)) << BigInt(next(32))) - BigInt(next(1000)));
    const text = `'${'xé漢'.repeat(next(6))}${'long '.repeat(next(20) === 0 ? next(900) : 0)}'`;
    return pick([
      whole,
      `-${next(300)}`,
      String(next(3)),
      `${next(1000)}.25`,
      text,
      text,
      'NULL',
      `x'${'0f'.repeat(next(40))}'`,
      `'${next(99)}'`,
    ]);
  };
  const names = NAMES.toSorted(() => next(3) - 1).slice(0, 1 + next(7));
  const own = names.map((name) => quoted(name, next(3)));
  const isKeyed = next(3) === 0;
  const isAlias = !isKeyed && next(3) === 0;
  const fields = own.map((name, at) => {
    if (at === 0 && isAlias) return `${name} INTEGER PRIMARY KEY`;
    const rule = pick(RULES)
      .replace('NOT NULL', "NOT NULL DEFAULT ''")
      .replace('UNIQUE', 'NOT NULL DEFAULT 0');
    return `${name} ${pick(TYPES)} ${rule.replace('CHECK (1, 2)', "CHECK ('a,)' <> ')')")}`;
  });
  const key = own.toSorted(() => next(3) - 1).slice(0, 1 + next(own.length));
  const sql = `CREATE TABLE t (${fields.join(pick([',', ' ,\n', ' -- ,(\n , ']))}
    ${isKeyed ? `, PRIMARY KEY (${key.join(', ')})` : ''}) ${isKeyed ? 'WITHOUT ROWID' : ''}`;
  const insert = (columns: readonly string[]): string[] =>
    Array.from({ length: next(60) }, () => {
      const all = columns.map((_, at) => (at === 0 && isAlias ? String(next(2 ** 32)) : value()));
      return `INSERT OR IGNORE INTO t (${columns.join(', ')}) VALUES (${all.join(', ')})`;
    });
  const later = next(2) === 0 ? [`"later 1"`, `[later 2]`] : [];
  const bytes = made(
    `PRAGMA page_size = ${pick([512, 1024, 4096])}`,
    `PRAGMA encoding = '${pick(['UTF-8', 'UTF-8', 'UTF-16le', 'UTF-16be'])}'`,
    `PRAGMA auto_vacuum = ${next(2)}`,
    sql,
    ...insert(own),
    ...later.map((name) => `ALTER TABLE t ADD COLUMN ${name} ${pick(TYPES)} DEFAULT ${value()}`),
    ...insert([...own, ...later]),
    ...(next(4) === 0 ? ['DELETE FROM t WHERE abs(random()) % 3 = 0'] : []),
    ...(next(4) === 0 && own.length > 1 && !isKeyed
      ? [`ALTER TABLE t RENAME COLUMN ${own.at(-1)} TO "new, name"`]
      : []),
  );
  return { bytes, sql };
};

test('300 tables that nobody thought of are what SQLite reads', async () => {
  let rows = 0;
  for (let seed = 1; seed <= 300; seed += 1) {
    const { bytes, sql } = anyTable(seed);
    using db = Database.deserialize(bytes);
    const { open } = await reading(bytes);
    const table = await open('t');
    const columns = db.query('SELECT name FROM pragma_table_info(?)').values('t');
    const mine = { sql, columns: table.columns, rows: await allOf(table) };
    const theirs = { sql, columns: columns.map(([name]) => name), rows: bySqlite(db, 't') };
    expect(mine as unknown).toEqual(theirs);
    rows += table.size;
  }
  expect(rows).toBeGreaterThan(5000);
});
