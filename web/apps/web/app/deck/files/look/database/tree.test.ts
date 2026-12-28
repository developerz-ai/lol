// Trees and chains of pages that a program has not written, or not to the end.
import { Database } from 'bun:sqlite';
import { expect, test } from '@ultimat3/testing';
import {
  allOf,
  exchanged,
  made,
  random,
  reading,
  textsOf,
  whyNot,
} from '../../../../../test/database-file';

const SIZE = 512;

const file = made(
  `PRAGMA page_size = ${SIZE}`,
  'CREATE TABLE good (a)',
  "INSERT INTO good VALUES ('here')",
  'CREATE TABLE t (a INTEGER PRIMARY KEY, b TEXT)',
  `WITH RECURSIVE n (i) AS (SELECT 1 UNION ALL SELECT i + 1 FROM n WHERE i < 1000)
   INSERT INTO t SELECT i, 'row ' || i || hex(zeroblob(20)) FROM n`,
  'CREATE TABLE k (a PRIMARY KEY, b) WITHOUT ROWID',
  'INSERT INTO k SELECT b, a FROM t LIMIT 500',
  'CREATE TABLE long (a TEXT)',
  'INSERT INTO long VALUES (hex(zeroblob(4000)))',
);

/** The pages of a table, of one kind. */
const pagesIn = (db: Database, table: string, kind: string): readonly number[] => {
  const query = 'SELECT pageno FROM dbstat WHERE name = ? AND pagetype = ? ORDER BY path';
  return db
    .query(query)
    .values(table, kind)
    .map(([page]) => Number(page));
};

const pagesOf = (table: string, kind: string): readonly number[] => {
  using db = Database.deserialize(file);
  return pagesIn(db, table, kind);
};
const [root = 0, inner = 0] = pagesOf('t', 'internal');
const leaves = pagesOf('t', 'leaf');
const pages = [
  1,
  ...leaves.slice(0, 5),
  ...['k', 'long', 'good'].flatMap((name) => pagesOf(name, 'leaf')),
];

const changed = (change: (data: DataView, start: (page: number) => number) => void): Uint8Array => {
  const out = new Uint8Array(file);
  change(new DataView(out.buffer), (page) => (page - 1) * SIZE);
  return out;
};

/** Why that table is not shown, when another one of the file still is. */
const whyOf = async (bytes: Uint8Array, name: string): Promise<string | undefined> => {
  const { open } = await reading(bytes);
  expect(await textsOf(await open('good'))).toEqual([['here']]);
  return whyNot(open(name).then(allOf));
};

test('a page that leads to one from before it has no end, and is refused', async () => {
  expect(await whyOf(file, 't')).toBe('it is shown');
  const leadingTo = (from: number, to: number): Uint8Array =>
    changed((data, start) => data.setUint32(start(from) + 8, to));
  const cases = [
    ['itself', leadingTo(root, root)],
    ['the first from below', leadingTo(inner, root)],
    ['the one beside it', leadingTo(root, inner)],
    ['a page of rows twice', leadingTo(inner, leaves[0] ?? 0)],
    ['no page', leadingTo(inner, 0)],
    ['one after the last', leadingTo(inner, 1_000_000)],
    ['rows, where pages of pages are', leadingTo(root, leaves.at(-1) ?? 0)],
    ['pages of another kind', changed((data, start) => data.setUint8(start(inner), 2))],
    ['rows of another kind', changed((data, start) => data.setUint8(start(leaves[3] ?? 0), 10))],
  ] as const;
  for (const [name, bytes] of cases) {
    expect([name, await whyOf(bytes, 't')]).toEqual([name, 'broken']);
  }
});

test('pages of pages with nothing else in them end as deep as SQLite goes', async () => {
  const deep = (levels: number): Promise<string | undefined> => {
    const bytes = changed((data, start) => {
      for (let level = 0; level < levels; level += 1) {
        const at = start(root + level);
        data.setUint32(at, 0x05000000);
        data.setUint32(at + 4, 0);
        data.setUint32(at + 8, level === levels - 1 ? good : root + level + 1);
      }
    });
    return whyOf(bytes, 't');
  };
  const [good = 0] = pagesOf('good', 'leaf');
  expect(root).toBeGreaterThan(good);
  expect([await deep(20), await deep(21)]).toEqual(['it is shown', 'broken']);
});

test('a large table with long keys, all over the file, is cut and not refused', async () => {
  const rows = `WITH RECURSIVE n (i) AS (SELECT 1 UNION ALL SELECT i + 1 FROM n WHERE i < 9000)
    SELECT hex(i * 7919 % 9001) || hex(zeroblob(440)) AS a FROM n`;
  const { open, asked } = await reading(
    made('CREATE TABLE k (a PRIMARY KEY) WITHOUT ROWID', `INSERT INTO k ${rows}`),
  );
  const table = await open('k');
  expect([table.more, table.size > 100, table.size < 9000]).toEqual([true, true, true]);
  expect(asked.reduce((sum, { length }) => sum + length, 0)).toBeLessThan(20_000_000);
  const keys = (await textsOf(table)).map(([key]) => key ?? '');
  expect(keys).toEqual(keys.toSorted());
  expect(new Set(keys).size).toBe(table.size);
});

test('a tree whose pages of pages alone are too many requests is still begun', async () => {
  const { open, asked } = await reading(
    made(
      'PRAGMA page_size = 512',
      'CREATE TABLE k (a PRIMARY KEY, i) WITHOUT ROWID',
      'CREATE TABLE other (a)',
      `CREATE TRIGGER far AFTER INSERT ON k WHEN new.i % 16 = 0
       BEGIN INSERT INTO other VALUES (zeroblob(70000)); END`,
      `WITH RECURSIVE n (i) AS (SELECT 1 UNION ALL SELECT i + 1 FROM n WHERE i < 8008)
       INSERT INTO k SELECT printf('%090d', i * 7919 % 8009), i FROM n`,
    ),
  );
  const table = await open('k');
  expect([table.more, table.size > 50, table.size < 8008]).toEqual([true, true, true]);
  expect(asked.length).toBeLessThan(600);
  const keys = (await textsOf(table)).map(([key]) => Number(key));
  expect(keys).toEqual(Array.from(keys, (_, at) => at + 1));
});

test('a long value that leads to itself, or ends too early, is refused', async () => {
  const [first = 0, second = 0] = pagesOf('long', 'overflow');
  expect(await whyOf(file, 'long')).toBe('it is shown');
  for (const next of [first, second, 0, 1_000_000]) {
    const bytes = changed((data, start) => data.setUint32(start(second), next));
    expect([next, await whyOf(bytes, 'long')]).toEqual([next, 'broken']);
  }
});

type Order = (chain: readonly number[]) => readonly number[];

/** A long value whose pages stand at these places, each after the other, and no longer where they were. */
const rechained = (bytes: Uint8Array, table: string, orderOf: Order): Uint8Array => {
  using db = Database.deserialize(bytes);
  const chain = pagesIn(db, table, 'overflow');
  const order = orderOf(chain);
  const out = new Uint8Array(bytes);
  const data = new DataView(out.buffer);
  for (const [at, page] of order.entries()) {
    const from = ((chain[at] ?? 0) - 1) * SIZE;
    out.set(bytes.subarray(from, from + SIZE), (page - 1) * SIZE);
    data.setUint32((page - 1) * SIZE, order[at + 1] ?? 0);
  }
  // Only the row itself still leads to the page that was the first.
  const [was = 0, now = 0] = [chain[0], order[0]];
  const places = pagesIn(db, table, 'leaf')
    .flatMap((page) => Array.from({ length: SIZE - 3 }, (_, at) => (page - 1) * SIZE + at))
    .filter((at) => data.getUint32(at) === was);
  expect(places.length).toBe(1);
  data.setUint32(places[0] ?? 0, now);
  return out;
};
const turned: Order = (chain) => chain.toReversed();

test('a long value whose pages stand from the last to the first is read, in few requests', async () => {
  const text = "'a' || replace(hex(zeroblob(4000)), '00', 'xyz ')";
  const plain = made(
    `PRAGMA page_size = ${SIZE}`,
    `CREATE TABLE t (a, b)`,
    `INSERT INTO t VALUES (${text}, 7)`,
  );
  const bytes = rechained(plain, 't', turned);
  using db = Database.deserialize(bytes);
  expect(db.query('SELECT length(a) AS n FROM t').get()).toEqual({ n: 16_001 });
  const { open, asked } = await reading(bytes);
  const table = await open('t');
  const [before, [row]] = [asked.length, await allOf(table)];
  expect(asked.length - before).toBeLessThan(3);
  expect(row?.map(({ text }) => text.length)).toEqual([10_000, 1]);
  expect(row?.[0]?.text).toEndWith('xyz xyz');
});

const remark = 'x'.repeat(200_000);
const statement = made(`PRAGMA page_size = ${SIZE}`, `CREATE TABLE t (a /* ${remark} */, b)`);

test('a long statement is read page after page, and not for each of them anew', async () => {
  const opened = async (bytes: Uint8Array) => {
    using db = Database.deserialize(bytes);
    expect(db.query('SELECT length(sql) AS n FROM sqlite_schema').get()).toEqual({ n: 200_028 });
    const { open, asked } = await reading(bytes);
    const before = asked.length;
    const { columns } = await open('t');
    return { columns, requests: asked.length - before };
  };
  const back = await opened(rechained(statement, 'sqlite_schema', turned));
  expect(back.columns).toEqual(['a', 'b']);
  expect(back.requests).toBeLessThan(20);

  // Of one that is longer than that nobody guesses the end, also where the beginning says enough.
  const longer = made(`CREATE TABLE t (a ANY) /* ${remark}${remark} */ STRICT`);
  expect((await (await reading(longer)).open('t')).columns).toEqual(['rowid']);
});

test('of a row in pieces all over the file the beginning is there, after not too many requests', async () => {
  const text = `substr(replace(hex(zeroblob(5000)), '0', 'x'), 1, 10000)`;
  const plain = made(
    `PRAGMA page_size = ${SIZE}`,
    'CREATE TABLE t (a, b, c, d, e, f)',
    `INSERT INTO t VALUES (${text}, ${text}, ${text}, ${text}, 7, NULL)`,
    'CREATE TABLE far (a)',
    'INSERT INTO far VALUES (zeroblob(20000000))',
  );
  using db = Database.deserialize(plain);
  const others = pagesIn(db, 'far', 'overflow');
  // So far from each other that none comes with another one.
  const { open, asked } = await reading(
    rechained(plain, 't', (chain) =>
      chain.map((_, at) => others[(at * 7919) % others.length] ?? 0),
    ),
  );
  const table = await open('t');
  const before = asked.length;
  const [row] = await allOf(table);
  expect(asked.length - before).toBeLessThan(45);
  const [a, b, c, ...rest] = row ?? [];
  expect([a?.text.length, a?.isCut, b?.text.length]).toEqual([10_000, undefined, 10_000]);
  expect([c?.isCut, (c?.text.length ?? 0) > 0, (c?.text.length ?? 0) < 10_000]).toEqual([
    true,
    true,
    true,
  ]);
  const far = 'Not read: too much has to be read before it';
  expect(rest.map(({ text }) => text)).toEqual([far, far, 'NULL']);
});

test('a long statement in pieces is given up, and the rows are there', async () => {
  const plain = made(
    `PRAGMA page_size = ${SIZE}`,
    `CREATE TABLE t (a /* ${remark} */, b)`,
    "INSERT INTO t VALUES (1, 'x')",
    'CREATE TABLE far (a)',
    'INSERT INTO far VALUES (zeroblob(20000000))',
  );
  using db = Database.deserialize(plain);
  const others = pagesIn(db, 'far', 'overflow');
  const { open, asked } = await reading(
    rechained(plain, 'sqlite_schema', (chain) =>
      chain.map((_, at) => others[(at * 7919) % others.length] ?? 0),
    ),
  );
  const before = asked.length;
  const table = await open('t');
  expect(asked.length - before).toBeLessThan(45);
  expect([table.columns, await textsOf(table)]).toEqual([['rowid', '1', '2'], [['1', '1', 'x']]]);
});

test('a row that says it is larger than the file, or of a kind that is none, is refused', async () => {
  const [page = 0] = pagesOf('good', 'leaf');
  // The one cell stands at the end of its page: its size, its number, its kinds and `here`.
  const at = page * SIZE - 8;
  const [size, , head, kind] = file.slice(at);
  expect([size, head, kind]).toEqual([6, 2, 21]);
  const why = async (from: number, ...bytes: readonly number[]): Promise<string | undefined> => {
    const out = new Uint8Array(file);
    out.set(bytes, from);
    return whyNot(reading(out).then(async ({ open }) => allOf(await open('good'))));
  };
  expect(await why(at, 6)).toBe('it is shown');
  expect(await why(at, 0)).toBe('broken');
  expect(await why(at, 255, 255, 255, 255, 255, 255, 255, 255)).toBe('broken');
  for (const wrong of [0, 7, 255]) expect(await why(at + 2, wrong)).toBe('broken');
  for (const wrong of [10, 11, 23, 255]) expect(await why(at + 3, wrong)).toBe('broken');
});

test('a file that lists more than anybody looks through is too much', async () => {
  const listing = (many: number, letters = 0): Promise<string | undefined> => {
    const bytes = made(
      'CREATE TABLE t (type, name, own, root, sql)',
      `WITH RECURSIVE n (i) AS (SELECT 1 UNION ALL SELECT i + 1 FROM n WHERE i < ${many})
       INSERT INTO t SELECT 'index', 'i', 't', 9, zeroblob(${letters}) FROM n`,
    );
    // The list of its tables leads to the rows of this one.
    bytes.set([5, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 2], 100);
    return whyNot(reading(bytes));
  };
  expect([await listing(20_000), await listing(20_001)]).toEqual(['it is shown', 'tooLong']);
  expect(await listing(19_000, 950)).toBe('tooLong');
});

test('a value is as large as its row, a row as its file, and neither is asked for more', async () => {
  const why = async (from: string, to: string, more = 200): Promise<string | undefined> => {
    const bytes = made(
      `PRAGMA page_size = ${more > 200 ? 65_536 : 512}`,
      'CREATE TABLE t (a)',
      `INSERT INTO t VALUES (zeroblob(${more}))`,
    );
    const { open } = await reading(exchanged(bytes, from, to));
    return whyNot(open('t').then(allOf));
  };
  // The size of the row, its number, the length of what follows, and the kind that says 200 bytes.
  const row = '\x81\x4b\x01\x03\x83\x1c';
  expect(await why(row, row)).toBe('it is shown');
  expect(await why(row, '\x81\x4b\x01\x03\xff\x7e')).toBe('broken');
  expect(await why(row, '\xbf\x7c\x01\x03\xff\x7e')).toBe('broken');
  // 3000 kinds of nothing, in place of one of many bytes.
  expect(await why('\x01\x03\xce\x1c', '\x01\x97\x38\x00', 5000)).toBe('tooLong');
});

test('of a file that was cut the tables are there that are whole', async () => {
  const { names } = await reading(file);
  expect(names).toEqual(['good', 't', 'k', 'long']);
  const half = file.slice(0, Math.floor(file.length / 2 / SIZE) * SIZE + 100);
  expect(await whyOf(half, 't')).toBe('broken');
  expect(await whyOf(half, 'long')).toBe('broken');
});

test('whatever stands in a damaged file, there is an end to it', async () => {
  const next = random(7);
  const ends = { shown: 0, broken: 0 };
  for (let turn = 0; turn < 150; turn += 1) {
    const bytes = new Uint8Array(file);
    for (let flips = 0; flips < 4; flips += 1) {
      const page = [root, inner, ...pages][next(pages.length + 2)] ?? 1;
      bytes[(page - 1) * SIZE + next(turn % 2 === 0 ? 16 : SIZE)] = next(256);
    }
    const why = await whyNot(
      reading(bytes).then(async ({ book }) => {
        for (const leaf of book) await allOf(await leaf.open());
      }),
    );
    expect(['it is shown', 'broken', 'tooLong']).toContain(why ?? '');
    ends[why === 'it is shown' ? 'shown' : 'broken'] += 1;
  }
  expect(Math.min(ends.shown, ends.broken)).toBeGreaterThan(20);
});
