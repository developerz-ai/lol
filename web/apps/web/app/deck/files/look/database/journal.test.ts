import { expect, test } from '@ultimat3/testing';
import { FILE, isAlike, Live, made, reading, textsOf } from '../../../../../test/database-file';

const JOURNAL = `${FILE}-journal`;
const NOTE =
  'A change to this database was begun and is not finished: app.db-journal stands beside it. So rows here can be from the middle of that change.';

const noteOf = async (files: Readonly<Record<string, Uint8Array>>, name = 't') =>
  (await (await reading(files)).open(name)).note;

/** One that is changed in its place, with more in it than SQLite has room for in this test. */
const inPlace = (...statements: readonly string[]): Live =>
  new Live(
    'PRAGMA journal_mode = DELETE',
    'CREATE TABLE t (a TEXT)',
    `WITH RECURSIVE n (i) AS (SELECT 1 UNION ALL SELECT i + 1 FROM n WHERE i < 200)
     INSERT INTO t SELECT 'old' || hex(zeroblob(500)) FROM n`,
    'PRAGMA cache_size = 1',
    ...statements,
  );

for (const synchronous of ['FULL', 'OFF']) {
  test(`a change that is half in the file is said, with synchronous = ${synchronous}`, async () => {
    using live = inPlace(`PRAGMA synchronous = ${synchronous}`);
    const before = live.files();
    expect(Object.keys(before)).toEqual([FILE]);
    await isAlike(before, live.db);

    live.run('BEGIN', "UPDATE t SET a = 'new' || substr(a, 4)");
    const during = live.files();
    live.run('ROLLBACK');
    // Nobody has ended it, and the file holds rows of it.
    const { open } = await reading(during);
    const table = await open('t');
    const starts = new Set((await textsOf(table)).map(([text]) => text?.slice(0, 3)));
    expect(starts.has('new')).toBe(true);
    expect(table.note).toBe(NOTE);
    await isAlike(live.files(), live.db);
  });
}

test('one that is still in the memory of its program has changed nothing yet', async () => {
  using live = inPlace('PRAGMA cache_size = 1000', 'BEGIN', "UPDATE t SET a = 'new'");
  const files = live.files();
  expect(files[JOURNAL]?.length).toBeGreaterThan(0);
  expect(await noteOf(files)).toBeUndefined();
});

test('what is left of a change that is whole says nothing', async () => {
  for (const mode of ['PERSIST', 'TRUNCATE']) {
    using live = inPlace(`PRAGMA journal_mode = ${mode}`, "UPDATE t SET a = 'new'");
    const files = live.files();
    expect([mode, (files[JOURNAL]?.length ?? -1) > 0]).toEqual([mode, mode === 'PERSIST']);
    await isAlike(files, live.db);
  }
});

const SIGN = [0xd9, 0xd5, 0x05, 0xf9, 0x20, 0xa1, 0x63, 0xd7];

test('only what begins like one, and has pages in it, is one', async () => {
  const file = made('CREATE TABLE t (a)');
  const noted = (...bytes: readonly number[]) =>
    noteOf({ [FILE]: file, [JOURNAL]: Uint8Array.from(bytes) });
  expect(await noted(...SIGN, 0, 0, 0, 1)).toBe(NOTE);
  expect(await noted(...SIGN, 255, 255, 255, 255)).toBe(NOTE);
  expect(await noted(...SIGN, 0, 0, 0, 0, 9)).toBeUndefined();
  expect(await noted(...SIGN, 1)).toBeUndefined();
  expect(await noted(...SIGN.slice(0, 7), 0, 0, 0, 0, 1)).toBeUndefined();
});

test('of a long one only the first part comes', async () => {
  const journal = Uint8Array.from([...SIGN, 0, 0, 0, 1, ...new Uint8Array(500_000)]);
  const { asked } = await reading({ [FILE]: made('CREATE TABLE t (a)'), [JOURNAL]: journal });
  const parts = asked.filter(({ path }) => path === JOURNAL);
  expect(parts.map(({ at, length }) => [at, length])).toEqual([[0, 32 * 1024]]);
});

test('it is said beside the other sentence, and of a file with no table to be seen', async () => {
  const journal = Uint8Array.from([...SIGN, 0, 0, 0, 1]);
  using live = new Live('CREATE TABLE t (a)', 'PRAGMA wal_checkpoint(TRUNCATE)');
  live.run('INSERT INTO t VALUES (zeroblob(17000000))');
  const both = await noteOf({ ...live.files(), [JOURNAL]: journal });
  expect(both).toStartWith('What was written last is not shown here. It stands in app.db-wal,');
  expect(both).toEndWith(` ${NOTE}`);
  expect(
    await noteOf(
      { [FILE]: made('CREATE TABLE t (a)', 'DROP TABLE t'), [JOURNAL]: journal },
      'app.db',
    ),
  ).toBe(NOTE);
});
