import { Database } from 'bun:sqlite';
import { expect, test } from '@ultimat3/testing';
import { allOf, bySqlite, isAlike, made, reading } from '../../../../../test/database-file';
import { stopwatch } from '../../../../../test/stopwatch';
import { createdBy, MOST_SQL } from './create';
import { wordsIn } from './words';

test('what is no statement of a table, or not all of one, is not guessed at', () => {
  const many = Array.from({ length: 2001 }, (_, at) => `c${at}`).join(',');
  const key = Array.from({ length: 2001 }, () => 'a').join(',');
  const none = [
    ...['', ' ', 'CREATE', 'CREATE TABLE t', 'CREATE TABLE t (', 'CREATE TABLE t (a', 'SELECT (1)'],
    ...['CREATE TABLE t ()', 'CREATE TABLE t (a,)', 'CREATE TABLE t (,a)', 'CREATE TABLE t (1)'],
    ...['CREATE TABLE t ("a)', "CREATE TABLE t (a DEFAULT 'x)", 'CREATE TABLE t ([a)'],
    ...['CREATE TABLE t (PRIMARY KEY (a))', 'CREATE TABLE t (a) WITHOUT ROWID'],
    'CREATE TABLE t (a, PRIMARY KEY (b)) WITHOUT ROWID',
    `CREATE TABLE t (${many})`,
    `CREATE TABLE t (a, PRIMARY KEY (${key})) WITHOUT ROWID`,
    `CREATE TABLE t (a) --${' '.repeat(MOST_SQL)}`,
  ];
  for (const sql of none) {
    expect([sql.slice(0, 60), createdBy(sql)]).toEqual([sql.slice(0, 60), undefined]);
  }
  expect(
    createdBy(`CREATE TABLE t (${many.slice(0, many.lastIndexOf(','))})`)?.columns.length,
  ).toBe(2000);
});

test('what is there in place of a value that was never written', () => {
  const missing = (rule: string) => createdBy(`CREATE TABLE t (a ${rule})`)?.columns[0]?.missing;
  expect(missing('')).toBe(null);
  expect(missing('DEFAULT')).toEqual({ sql: '' });
  for (const sql of ['CURRENT_TIMESTAMP', '(b)', '(1 + 2)', '0x', '0x1FFFFFFFFFFFFFFFF', '-b']) {
    expect(missing(`DEFAULT ${sql}`)).toEqual({ sql });
  }
});

test('a number in place of one is the number SQLite reads, however many digits it has', async () => {
  const digits = [
    ...['0', '7', '9007199254740993', '999999999999999999', '9223372036854775295'],
    ...[
      '9223372036854775807',
      '9223372036854775808',
      '9223372036854776833',
      '18446744073709551617',
    ],
  ];
  const numbers = [
    ...digits.flatMap((some) => ['', '0', '000', '0'.repeat(25)].map((zeros) => `${zeros}${some}`)),
    ...['0x1F', '0X0020000000000001', '0x00007FFFFFFFFFFFFFFF', '0x00000000000000000000F'],
    ...['0xFFFFFFFFFFFFFFFF', '000_9_007_199_254_740_993', '009007199254740993.0', '0001.50'],
    ...['9007199254740992.5', '3.14159265358979323846', '001e3', '1e-7', '1e18', '1e19', '1e999'],
  ];
  const said = numbers.flatMap((one) => [one, `-${one}`, `+${one}`, `(- ${one})`]);
  const types = ['', 'INTEGER', 'TEXT', 'REAL', 'NUMERIC'];
  const bytes = made(
    ...types.flatMap((type, at) => [
      `CREATE TABLE t${at} (a)`,
      `INSERT INTO t${at} VALUES (1)`,
      ...[...said, ...numbers.flatMap((one) => [`'${one}'`, `' -${one}\n'`])].map(
        (one, own) => `ALTER TABLE t${at} ADD COLUMN "c${own}" ${type} DEFAULT ${one}`,
      ),
    ]),
  );
  using db = Database.deserialize(bytes);
  expect(await isAlike(bytes, db)).toBe(types.length);
  // There is no such whole number, and what SQLite makes of it depends on the column.
  const none = createdBy('CREATE TABLE t (a INTEGER DEFAULT -0x08000000000000000)');
  expect(none?.columns[0]?.missing).toEqual({ sql: '-0x08000000000000000' });
});

test('one with very many digits does not hold the page', () => {
  const long = '0'.repeat(40_000);
  const spent = stopwatch();
  for (const value of [`'${long}x'`, `'${long}7'`, `${long}7`, `0x${long}7`]) {
    expect(createdBy(`CREATE TABLE t (a INTEGER DEFAULT ${value})`)?.columns).toHaveLength(1);
  }
  expect(spent()).toBeLessThan(1000);
});

test('words, names, texts and numbers are told apart as SQLite does', () => {
  const told = (sql: string) => wordsIn(sql)?.map(({ is, text }) => `${is} ${text}`);
  expect(told(`a_1$é "b""c" [d"] \`e\`\`\` 'f''' x'0F' X'' 1.5e-3+2 .5 0x1F-1 1_0 .a`)).toEqual([
    ...['word a_1$é', 'name b"c', 'name d"', 'name e`', "text f'", 'bytes 0F', 'bytes '],
    ...['number 1.5e-3', 'sign +', 'number 2', 'number .5', 'number 0x1F', 'sign -', 'number 1'],
    ...['number 1_0', 'sign .', 'word a'],
  ]);
  expect(told('a--b"\nc/* " \n*/d /* e')).toEqual(['word a', 'word c', 'word d']);
  expect(told('a -- "b')).toEqual(['word a']);
  // The number goes on after a sign only where that is the one of its power.
  expect(told('0xE+1 1e+a')).toEqual([
    ...['number 0xE', 'sign +', 'number 1', 'number 1e', 'sign +', 'word a'],
  ]);
});

/** Each has a column `a`, which 5 is put into, and what SQLite calls it. */
const STATEMENTS = [
  // Which one is the number of the row.
  ...['a INTEGER PRIMARY KEY', 'a integer PRIMARY KEY ASC', 'a INTEGER PRIMARY KEY DESC'],
  ...['a "INTEGER" PRIMARY KEY', 'a INTEGER(4) PRIMARY KEY', 'a INT PRIMARY KEY', 'a PRIMARY KEY'],
  ...['b, a INTEGER, PRIMARY KEY (a)', 'b, a INTEGER, PRIMARY KEY (a DESC)', 'a INTEGER UNIQUE'],
  ...['b, a INTEGER, PRIMARY KEY ("A" COLLATE NOCASE)', 'b, a INTEGER, PRIMARY KEY (a, b)'],
  ...['b, a INTEGER, UNIQUE (b) PRIMARY KEY (a) CHECK (a > 0)', 'b, a REAL, PRIMARY KEY (a)'],
  ...['a INTEGER CONSTRAINT "primary" PRIMARY KEY ON CONFLICT REPLACE AUTOINCREMENT, b'],
  ...[
    'a INTEGER NOT NULL DEFAULT 1 CHECK (a <> 7) PRIMARY KEY',
    'b, "a" INTEGER, PRIMARY KEY (\'a\')',
  ],
  // Which one has numbers with a point.
  ...[
    'a REAL',
    'a real',
    'a DOUBLE PRECISION',
    'a FLOAT',
    'a FLOATING POINT',
    'a REAL BLOB',
    'a "REAL"',
  ],
  ...[
    'a REALINT',
    'a CHAR REAL',
    'a REAL /* int */ NOT NULL',
    'a DOUBLE(3, 2)',
    'a TEXT',
    'a CLOB',
  ],
  ...['a REAL GENERATED', 'a GENERATED REAL', 'a DOUBLE/* int */PRECISION', 'a STRING'],
  // Only the letters from A to Z have two forms.
  ...['a, "É" INTEGER, "é" INTEGER, PRIMARY KEY ("É")', 'a, "é" INTEGER, "É", PRIMARY KEY ("é")'],
  ...[
    'a, "É" DEFAULT 1, "é" DEFAULT 2, PRIMARY KEY ("É")) WITHOUT ROWID --',
    'a INTEGER prımary key',
  ],
  // What else can stand there.
  ...[
    'a DEFAULT (1 + (2)), b DEFAULT CURRENT_TIMESTAMP COLLATE NOCASE',
    'a NULL, key, replace, "", [ ]',
  ],
  ...['a REFERENCES o (x) ON DELETE SET DEFAULT ON UPDATE SET NULL DEFERRABLE INITIALLY DEFERRED'],
  ...['a, FOREIGN KEY (a) REFERENCES o (x) MATCH FULL', "a CHECK (a <> ')') -- ,b\n, 'c' /* ,d */"],
  ...['a COLLATE "binary" DEFAULT - 3, b COLLATE nocase', "a DEFAULT 'CREATE TABLE x (y)'"],
];

test('the columns of a table are those that SQLite finds in the same statement', async () => {
  for (const own of STATEMENTS) {
    const bytes = made(`CREATE TABLE t (${own})`, 'INSERT INTO t (a) VALUES (5)');
    using db = Database.deserialize(bytes);
    const { open } = await reading(bytes);
    const table = await open('t');
    const names = db.query('SELECT name FROM pragma_table_info(?)').values('t');
    // A time is written when the row is.
    const mine = { own, columns: table.columns, rows: await allOf(table) };
    expect(mine as unknown).toEqual({
      own,
      columns: names.map(([name]) => name),
      rows: bySqlite(db, 't'),
    });
  }
});

test('one made from a question, and one that was changed later', async () => {
  const bytes = made(
    "CREATE TABLE o (a INTEGER, b REAL, c TEXT, d AS (a * 2)); INSERT INTO o VALUES (1, 2, '3')",
    'CREATE TABLE IF NOT EXISTS main.t AS SELECT a, b, c, a + 1.0, count(*) AS "x,y" FROM o',
    'ALTER TABLE o DROP COLUMN b',
    'ALTER TABLE o RENAME COLUMN c TO "c ("',
    'ALTER TABLE o RENAME TO "o "" new"',
  );
  using db = Database.deserialize(bytes);
  const { open, names } = await reading(bytes);
  expect(names).toEqual(['o " new', 't']);
  const [o, t] = [await open('o " new'), await open('t')];
  expect([o.columns, t.columns]).toEqual([
    ['a', 'c (', 'd'],
    ['a', 'b', 'c', 'a + 1.0', 'x,y'],
  ]);
  expect(await allOf(t)).toEqual(bySqlite(db, 't') as never);
  expect((await allOf(o))[0]?.map(({ text }) => text)).toEqual(['1', '3', 'AS (a * 2)']);
});
