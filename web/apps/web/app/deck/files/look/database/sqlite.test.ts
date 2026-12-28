import { constants, Database } from 'bun:sqlite';
import { mkdtempSync, readFileSync, rmSync } from 'node:fs';
import { tmpdir } from 'node:os';
import { join } from 'node:path';
import { expect, test } from '@ultimat3/testing';
import {
  allOf,
  bySqlite,
  exchanged,
  isAlike,
  made,
  reading,
  textsOf,
  whyNot,
} from '../../../../../test/database-file';
import { realOf } from './cells';

const isRead = async (bytes: Uint8Array, note?: string): Promise<number> => {
  using db = Database.deserialize(bytes);
  // Not without waiting: the database is closed at the end of this.
  return await isAlike(bytes, db, note);
};

test('a file that is damaged or locked is refused, and one that only begins like SQLite', async () => {
  const good = made('CREATE TABLE t (a)');
  const { length } = good;
  const wrong = (at: number, ...bytes: readonly number[]): Uint8Array => {
    const out = good.slice();
    out.set(bytes, at);
    return out;
  };
  const bad: Readonly<Record<string, Uint8Array>> = {
    'another sign': wrong(0, 0x73),
    'only the sign': good.slice(0, 16),
    'a page of 1000': wrong(16, 0x03, 0xe8),
    'a page of 256': wrong(16, 0x01, 0x00),
    'no page': wrong(16, 0, 0),
    'nothing usable': wrong(16, 0x02, 0x00, 2, 2, 100),
    'a later kind': wrong(18, 3, 3),
    'no such letters': wrong(56, 0, 0, 0, 9),
    'no such page': wrong(100, 7),
    'more cells than fit': wrong(103, 0xff, 0xff),
    'a cell that is nowhere': wrong(108, 0xff, 0xff),
    'a cell in its own list': wrong(108, 0, 0),
    'half a page': good.slice(0, length / 2 - 100),
  };
  for (const [name, bytes] of Object.entries(bad)) {
    expect([name, await whyNot(reading(bytes))]).toEqual([name, 'broken']);
  }
  expect(await whyNot(reading(good))).toBe('it is shown');
});

const NUMBERS = [
  ...['0', '1', '-1', '2', '127', '-128', '128', '-129', '32767', '-32768', '32768', '8388607'],
  ...['-8388608', '8388608', '2147483647', '-2147483648', '2147483648', '140737488355327'],
  ...['-140737488355328', '140737488355328', '9007199254740993', '-9007199254740993'],
  ...['9223372036854775807', '-9223372036854775808'],
];

test('every kind of value is what SQLite reads, and no digit of a large number is lost', async () => {
  const values = [
    ...NUMBERS,
    ...['0.1', '-2.5', '5.0', '1e300', '9e999', '-9e999', 'NULL', "''", "'a'", "'é 漢 😀'"],
    ...[
      "x''",
      "x'00ff'",
      "'line\nline'",
      "'a' || char(27, 8238) || 'b'",
      'zeroblob(16)',
      'zeroblob(17)',
      'zeroblob(3000)',
    ],
  ];
  const bytes = made(
    'CREATE TABLE t (n INTEGER PRIMARY KEY, a, r REAL, x TEXT)',
    ...values.map((value) => `INSERT INTO t (a, r, x) VALUES (${value}, ${value}, ${value})`),
    // And of a row.
    'CREATE TABLE k (n INTEGER PRIMARY KEY)',
    ...NUMBERS.map((value) => `INSERT INTO k VALUES (${value})`),
  );
  expect(await isRead(bytes)).toBe(2);
  const { open } = await reading(bytes);
  const table = await open('t');
  expect(table.columns).toEqual(['n', 'a', 'r', 'x']);
  const rows = await allOf(table);
  expect(rows.slice(0, NUMBERS.length).map((row) => row[1]?.text)).toEqual(NUMBERS);
  const [zeros] = await table.rows(rows.length - 1, rows.length);
  expect(zeros?.[1]).toEqual({
    is: 'bytes',
    text: `3kB: ${Array.from({ length: 16 }, () => '00').join(' ')}`,
    isCut: true,
  });
});

test('a number with a point is written as SQLite writes it, with digits that say this very one', () => {
  using db = new Database(':memory:');
  const query = db.query<{ text: string }, [number]>('SELECT CAST(? + 0.0 AS TEXT) AS text');
  const plain = [
    ...[0, -0, 1, -1, 0.5, 100_000, 123_456.789, 1e15, 1e16, 1e17, 1e21, 1.5e22, 1e100, 2.5e-7],
    ...[0.0001, 0.00012, 0.00001, -1.25e-9, Infinity, -Infinity, 9_007_199_254_740_992],
  ];
  for (const value of plain) expect(realOf(value)).toBe(query.get(value)?.text ?? '');
  for (const value of [0.1 + 0.2, 1 / 3, 5e-324, 1.7976931348623157e308, 88.93191083334386]) {
    expect(Number(realOf(value))).toBe(value);
  }
  expect(realOf(1 / 3)).toBe('0.3333333333333333');
});

for (const size of [512, 1024, 65_536]) {
  test(`pages of ${size}, a table with pages of pages of pages, and long rows`, async () => {
    const bytes = made(
      `PRAGMA page_size = ${size}`,
      'CREATE TABLE t (a INTEGER PRIMARY KEY, b TEXT, c REAL)',
      `WITH RECURSIVE n (i) AS (SELECT 1 UNION ALL SELECT i + 1 FROM n WHERE i < 6000)
       INSERT INTO t SELECT i * 3, 'row ' || i || substr(hex(zeroblob(40)), 1, i % 70), i / 4.0 FROM n`,
      'DELETE FROM t WHERE a % 7 = 0',
      'CREATE TABLE k (a TEXT, b INTEGER, PRIMARY KEY (a, b)) WITHOUT ROWID',
      "INSERT INTO k SELECT 'key ' || (a % 100), a FROM t",
      'CREATE TABLE long (a TEXT, b, c)',
      `INSERT INTO long SELECT substr(hex(zeroblob(4400)), 1, a * 21), a, 'after' FROM t LIMIT 140`,
    );
    using db = Database.deserialize(bytes);
    const inner = "SELECT count(*) AS n FROM dbstat WHERE name = 't' AND pagetype = 'internal'";
    if (size === 512) expect((db.query(inner).get() as { n: number }).n).toBeGreaterThan(5);
    expect(await isRead(bytes)).toBe(3);

    const { open } = await reading(bytes);
    for (const name of ['t', 'k']) {
      const table = await open(name);
      const all = bySqlite(db, name);
      for (const [from, to] of [
        [0, 1],
        [77, 78],
        [100, 900],
        [table.size - 3, table.size],
        [5, 5],
      ]) {
        expect(await table.rows(from ?? 0, to ?? 0)).toEqual(all.slice(from, to) as never);
      }
    }
  });
}

test('what an extension keeps for itself at the end of each page is no part of a row', async () => {
  const folder = mkdtempSync(join(tmpdir(), 'look-sqlite-'));
  const path = join(folder, 'app.db');
  const { SQLITE_OPEN_URI, SQLITE_OPEN_READWRITE, SQLITE_OPEN_CREATE } = constants;
  try {
    const flags = SQLITE_OPEN_URI | SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE;
    using db = new Database(':memory:', flags);
    db.run('CREATE TABLE t (a, b TEXT)');
    for (let row = 1; row < 60; row += 1) {
      db.run(`INSERT INTO t VALUES (${row}, substr(hex(zeroblob(4400)), 1, ${row * 150}))`);
    }
    db.run(`VACUUM INTO 'file:${path}?reserve=40'`);
    const bytes = new Uint8Array(readFileSync(path));
    expect(bytes[20]).toBe(40);
    expect(await isRead(bytes)).toBe(1);
  } finally {
    rmSync(folder, { recursive: true });
  }
});

test('of a long text only the beginning comes, and what stands far behind one does not', async () => {
  const long = (letters: number): string => `replace(hex(zeroblob(${letters / 2})), '0', 'é')`;
  const { open, asked } = await reading(
    made(
      'CREATE TABLE t (a TEXT, b BLOB, c INTEGER, d TEXT, e)',
      `INSERT INTO t VALUES (${long(5000)}, x'01', 2, 'x', 7)`,
      `INSERT INTO t VALUES (${long(5002)}, x'01', 2, 'x', 7)`,
      `INSERT INTO t VALUES ('a' || ${long(5000)}, x'01', 2, 'x', 7)`,
      `INSERT INTO t VALUES ('a', zeroblob(70000), 3, 'x', NULL)`,
    ),
  );
  const table = await open('t');
  const before = asked.length;
  const [fits, cut, half, far] = await allOf(table);
  expect(fits?.[0]).toEqual({ text: 'é'.repeat(5000) });
  // Nothing but the text: it can be copied.
  expect(cut?.[0]).toEqual({ text: 'é'.repeat(5000), isCut: true });
  // In the middle of a letter, which is left out.
  expect(half?.[0]).toEqual({ text: `a${'é'.repeat(4999)}`, isCut: true });
  expect(cut?.slice(1).map(({ text }) => text)).toEqual(['1B: 01', '2', 'x', '7']);
  const words = 'Not read: too much has to be read before it';
  expect(far).toEqual([
    { text: 'a' },
    { is: 'bytes', text: `68kB: ${'00 '.repeat(16)}`.trim(), isCut: true },
    ...[words, words].map((text) => ({ is: 'none' as const, text })),
    // That there is nothing stands at the beginning of the row.
    { is: 'none', text: 'NULL' },
  ]);
  expect(asked.length - before).toBeLessThan(3);
});

test('nothing is read of a long value for the sake of one that is nothing', async () => {
  const { open, asked } = await reading(
    made('CREATE TABLE t (a, b)', 'INSERT INTO t VALUES (zeroblob(60000), NULL)'),
  );
  const table = await open('t');
  const before = asked.length;
  expect((await textsOf(table))[0]?.[1]).toBe('NULL');
  expect(asked.length).toBe(before);
});

test('columns that were added later have their default in the rows from before', async () => {
  const types = ['', 'TEXT', 'INTEGER', 'REAL', 'NUMERIC', 'BLOB', 'ANY'];
  const defaults = [
    ...['5', '-5', '+5', '5.0', '1.50', '-1.50', '.5', '5.', '1e3', '1e30', '0x1F', '1_000', '007'],
    ...["'5'", "'5.0'", "' 7 '", "'abc'", "''", "'1e3'", "'it''s'", "x'4142'", 'NULL', 'true'],
    ...['FALSE', 'foo', '"bar"', '(5)', '((-5))', "('x')", '(true)', '-0.0', '9223372036854775807'],
    ...[
      '9223372036854775808',
      '-9223372036854775808',
      '0xFFFFFFFFFFFFFFFF',
      '12345678901234567890',
      '-9223372036854775809',
      "'\u00a05'",
      "'\t5\n'",
      "'9223372036854775807 '",
      '0.0',
      '1e400',
    ],
  ];
  const bytes = made(
    ...types.flatMap((type, at) => [
      `CREATE TABLE t${at} (a, CHECK (a > 0))`,
      `INSERT INTO t${at} VALUES (1)`,
      ...defaults.map(
        (value, own) => `ALTER TABLE t${at} ADD COLUMN "c${own}" ${type} DEFAULT ${value}`,
      ),
      `INSERT INTO t${at} (a) VALUES (2)`,
    ]),
  );
  expect(await isRead(bytes)).toBe(types.length);

  // In a strict table a column of any kind has each value as it was written.
  const strict = made(
    'CREATE TABLE t (a ANY, b INTEGER) STRICT',
    'INSERT INTO t VALUES (1, 1)',
    ...defaults.map((value, own) => `ALTER TABLE t ADD COLUMN "c${own}" any DEFAULT ${value}`),
  );
  expect(await isRead(strict)).toBe(1);

  const { open } = await reading(
    made(
      'CREATE TABLE t (a)',
      'INSERT INTO t VALUES (1)',
      "ALTER TABLE t ADD COLUMN b DEFAULT (CAST('5' AS INTEGER))",
      "ALTER TABLE t ADD COLUMN c DEFAULT -'5'",
      'ALTER TABLE t ADD COLUMN d REFERENCES t (a) ON DELETE SET DEFAULT ON UPDATE CASCADE',
      'INSERT INTO t (a) VALUES (2)',
    ),
  );
  expect(await textsOf(await open('t'))).toEqual([
    ['1', "DEFAULT (CAST('5' AS INTEGER))", "DEFAULT -'5'", 'NULL'],
    ['2', '5', '-5', 'NULL'],
  ]);
});

test('a table without row numbers has its columns in their own order, whatever its key is', async () => {
  const keys = [
    'PRIMARY KEY (c, a)',
    'UNIQUE (b), PRIMARY KEY (d DESC, B COLLATE NOCASE)',
    'CONSTRAINT k PRIMARY KEY ("a", c, a) CHECK (a <> 7)',
    'PRIMARY KEY (b, b COLLATE nocase, a)',
    'PRIMARY KEY (e, d)',
  ];
  const bytes = made(
    ...keys.flatMap((key, at) => [
      `CREATE TABLE t${at} (a INTEGER, b TEXT, c REAL, d, e TEXT COLLATE rtrim, ${key}) WITHOUT ROWID`,
      `INSERT INTO t${at} VALUES (1, 'B', 2, x'00', 'e'), (2, 'a', 1.5, 4, 'f'), (0, 'c', -3, 'd', 'g')`,
      `ALTER TABLE t${at} ADD COLUMN f DEFAULT 9`,
    ]),
    'CREATE TABLE one (a, b INTEGER PRIMARY KEY, c) WITHOUT ROWID',
    "INSERT INTO one VALUES ('x', 2, 'y'), ('z', 1, 'w')",
  );
  expect(await isRead(bytes)).toBe(keys.length + 1);
});

test('letters of two bytes, from either end', async () => {
  for (const encoding of ['UTF-16le', 'UTF-16be']) {
    const bytes = made(
      `PRAGMA encoding = '${encoding}'`,
      'CREATE TABLE "täble 漢" ("cölumn" TEXT)',
      "INSERT INTO \"täble 漢\" VALUES ('aé漢😀'), (replace(hex(zeroblob(4000)), '0', 'é'))",
    );
    const { open, names } = await reading(bytes);
    expect(names).toEqual(['täble 漢']);
    const table = await open('täble 漢');
    expect(table.columns).toEqual(['cölumn']);
    const cut = { text: 'é'.repeat(5000), isCut: true };
    expect(await allOf(table)).toEqual([[{ text: 'aé漢😀' }], [cut]]);
  }
});

test('views and virtual tables have no rows; what an index keeps for itself comes last', async () => {
  const bytes = made(
    "CREATE VIRTUAL TABLE docs USING fts5 (words, content='')",
    'CREATE VIRTUAL TABLE places USING rtree (id, x0, x1)',
    'CREATE TABLE n (a INTEGER PRIMARY KEY AUTOINCREMENT)',
    'INSERT INTO n VALUES (4)',
    'CREATE VIEW v AS SELECT a FROM n',
    'CREATE INDEX i ON n (a)',
    'CREATE TABLE my_content (a)',
    'CREATE TABLE docs_mine (a)',
  );
  const { names } = await reading(bytes);
  expect(names.slice(0, 3)).toEqual(['n', 'my_content', 'docs_mine']);
  expect(names.slice(3).toSorted()).toEqual([
    ...['docs_config', 'docs_data', 'docs_docsize', 'docs_idx'],
    ...['places_node', 'places_parent', 'places_rowid', 'sqlite_sequence'],
  ]);
  const note = (what: string): string =>
    `Not shown here: ${what}. The file has no rows of them: only SQLite can work those out.`;
  // Once, and not over each table.
  expect(await isRead(bytes, note('1 view and 2 virtual tables'))).toBe(names.length);
  const views = await reading(made('CREATE VIEW v AS SELECT 1', 'CREATE VIEW w AS SELECT 1'));
  const table = await views.book[0]?.open();
  expect([views.book.length, table?.size, table?.note]).toEqual([1, 0, note('2 views')]);
});

test('a table whose name is too long to read on to its first page is no virtual one', async () => {
  const named = (letters: number): string => `"${'n'.repeat(letters)}"`;
  const bytes = made(
    'CREATE TABLE t (a)',
    `CREATE TABLE ${named(5000)} (b INTEGER PRIMARY KEY, c)`,
    `INSERT INTO ${named(5000)} VALUES (7, 'here')`,
    `CREATE TABLE ${named(200_000)} (a)`,
    `CREATE VIRTUAL TABLE ${named(4200)} USING rtree (id, x0, x1)`,
  );
  const { book } = await reading(bytes);
  const [t, long, longest] = book;
  // One without rows is known by that alone, however long its name is.
  expect((await t?.open())?.note).toStartWith('Not shown here: 1 virtual table. The file');
  const table = (await long?.open()) ?? expect.unreachable('it is not there');
  expect([table.columns, await textsOf(table)]).toEqual([['b', 'c'], [['7', 'here']]]);
  expect(await whyNot(longest?.open() ?? Promise.resolve())).toBe('tooLong');
});

test('of a computed column it says how; a stored one is read', async () => {
  const { open } = await reading(
    made(
      `CREATE TABLE t (a INT, b INT GENERATED ALWAYS AS (a * 2) VIRTUAL, c AS (a + 1) STORED, d TEXT,
        e AS (a || '${'x'.repeat(90)}'))`,
      "INSERT INTO t (a, d) VALUES (3, 'd')",
    ),
  );
  const table = await open('t');
  expect(table.columns).toEqual(['a', 'b', 'c', 'd', 'e']);
  const long = `AS (a || '${'x'.repeat(100)}`.slice(0, 80);
  expect(await textsOf(table)).toEqual([['3', 'AS (a * 2)', '4', 'd', `${long}…`]]);
});

test('eight bytes that are no number are no value, as for SQLite', async () => {
  const bytes = made('CREATE TABLE t (a)', 'INSERT INTO t VALUES (-1.0000000000000002)');
  const { open } = await reading(
    exchanged(bytes, '\xbf\xf0\0\0\0\0\0\x01', '\x7f\xf8\0\0\0\0\0\x01'),
  );
  expect(await allOf(await open('t'))).toEqual([[{ is: 'none', text: 'NULL' }]]);
});

test('a statement that cannot be read leaves the rows, with numbers over them', async () => {
  const bytes = made(
    'CREATE TABLE t (a INTEGER PRIMARY KEY, b)',
    "INSERT INTO t VALUES (7, 'x')",
    'ALTER TABLE t ADD COLUMN c',
    "INSERT INTO t VALUES (8, 'y', 9)",
    'CREATE TABLE k (a, b PRIMARY KEY) WITHOUT ROWID',
    'INSERT INTO k VALUES (1, 2)',
  );
  const { open } = await reading(
    exchanged(exchanged(bytes, 'TABLE t (', 'TABLE t ['), 'TABLE k (', "TABLE k '"),
  );
  const [t, k] = [await open('t'), await open('k')];
  expect(t.columns).toEqual(['rowid', '1', '2', '3']);
  expect(await textsOf(t)).toEqual([
    ['7', 'NULL', 'x'],
    ['8', 'NULL', 'y', '9'],
  ]);
  expect([k.columns, await textsOf(k)]).toEqual([['1', '2'], [['2', '1']]]);
  // It can be read, and is not of this table: that one has its rows in another order.
  const other = await reading(exchanged(bytes, 'WITHOUT ROWID', 'WITHIN ROWIDS'));
  expect((await other.open('k')).columns).toEqual(['1', '2']);
});

test('a huge table is there after two megabytes of it, and says that there is more', async () => {
  const bytes = made(
    'CREATE TABLE small (a)',
    'INSERT INTO small VALUES (1)',
    'CREATE TABLE t (a INTEGER PRIMARY KEY, b BLOB)',
    `WITH RECURSIVE n (i) AS (SELECT 1 UNION ALL SELECT i + 1 FROM n WHERE i < 30000)
     INSERT INTO t SELECT i, zeroblob(900) FROM n`,
  );
  expect(bytes.length).toBeGreaterThan(28_000_000);
  const { open, asked } = await reading(bytes);
  const read = (): number => asked.reduce((sum, { length }) => sum + length, 0);
  expect(read()).toBeLessThan(100_000);
  const table = await open('t');
  expect(read()).toBeLessThan(2_500_000);
  expect([table.more, table.size > 1000, table.size < 3000]).toEqual([true, true, true]);
  const [last] = await table.rows(table.size - 1, table.size);
  expect(last?.[0]?.text).toBe(String(table.size));
  expect(await textsOf(await open('small'))).toEqual([['1']]);
});

test('of two large tables the last one is kept, and the other one asked for again', async () => {
  const rows = `WITH RECURSIVE n (i) AS (SELECT 1 UNION ALL SELECT i + 1 FROM n WHERE i < 2500)
    SELECT i, zeroblob(4000) FROM n`;
  const { open, asked } = await reading(
    made(`CREATE TABLE a AS ${rows}`, `CREATE TABLE b AS ${rows}`),
  );
  const [a, b] = [await open('a'), await open('b')];
  expect([a.size, a.more, b.size, b.more]).toEqual([2500, false, 2500, false]);
  const before = asked.length;
  await b.rows(0, 100);
  expect(asked.length).toBe(before);
  const [first] = await a.rows(0, 100);
  expect([asked.length > before, first?.[0]?.text]).toEqual([true, '1']);
});

test('pages of two tables that grew together are read with what is between them', async () => {
  const { open, asked } = await reading(
    made(
      'CREATE TABLE a (x)',
      'CREATE TABLE b (x)',
      'CREATE TRIGGER both AFTER INSERT ON a BEGIN INSERT INTO b VALUES (new.x); END',
      `WITH RECURSIVE n (i) AS (SELECT 1 UNION ALL SELECT i + 1 FROM n WHERE i < 1000)
       INSERT INTO a SELECT zeroblob(900) FROM n`,
    ),
  );
  const table = await open('a');
  expect([table.size, table.more]).toEqual([1000, false]);
  expect(asked.length).toBeLessThan(25);
});

test('rows of each length, about where they no longer fit on a page', async () => {
  const lengths = `WITH RECURSIVE n (i) AS (SELECT 1 UNION ALL SELECT i + 1 FROM n WHERE i < 1100)
    SELECT i, substr(hex(zeroblob(600)), 1, i) FROM n`;
  const bytes = made(
    'PRAGMA page_size = 512',
    'CREATE TABLE t (a, b)',
    `INSERT INTO t ${lengths}`,
    'CREATE TABLE k (a PRIMARY KEY, b) WITHOUT ROWID',
    `INSERT INTO k ${lengths}`,
  );
  expect(await isRead(bytes)).toBe(2);
});
