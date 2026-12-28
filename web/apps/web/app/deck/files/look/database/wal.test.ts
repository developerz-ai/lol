import { expect, test } from '@ultimat3/testing';
import {
  allOf,
  bySqlite,
  FILE,
  isAlike,
  Live,
  reading,
  textsOf,
  whyNot,
} from '../../../../../test/database-file';

const WAL = `${FILE}-wal`;
const FRAME = 24 + 4096;

/** A thousand letters, so that a few rows are a page. */
const rows = (letter: string, many: number): string =>
  `WITH RECURSIVE n (i) AS (SELECT 1 UNION ALL SELECT i + 1 FROM n WHERE i < ${many})
   INSERT INTO t SELECT '${letter}' || i || replace(hex(zeroblob(500)), '0', '${letter}') FROM n`;

test('what was written last is read from beside the file, and not what was begun', async () => {
  using live = new Live('CREATE TABLE t (a TEXT)', rows('a', 20));
  live.run('PRAGMA wal_checkpoint(TRUNCATE)');
  await isAlike(live.files(), live.db);

  live.run(rows('b', 20), "UPDATE t SET a = 'new' WHERE rowid = 3", 'CREATE TABLE later (x)');
  const written = live.files();
  await isAlike(written, live.db);
  const { open } = await reading(written);
  expect((await textsOf(await open('t')))[2]).toEqual(['new']);
  // Without it the file is the one from before.
  const old = await reading({ [FILE]: written[FILE] ?? new Uint8Array() });
  expect(old.names).toEqual(['t']);
  expect((await old.open('t')).size).toBe(20);

  const before = bySqlite(live.db, 't');
  live.run('PRAGMA cache_size = 1', 'BEGIN', rows('c', 200), "UPDATE t SET a = 'never'");
  const during = live.files();
  live.run('ROLLBACK');
  // SQLite had no room for all of it, so some stands in the file already.
  expect(during[WAL]?.length).toBeGreaterThan((written[WAL]?.length ?? 0) + 10 * FRAME);
  // It sums up anew only at the end what it has written twice: here all of it is as if it were right.
  const right = resummed(during[WAL] ?? new Uint8Array(), () => undefined, true);
  for (const files of [during, { ...during, [WAL]: right }]) {
    const { open: opened } = await reading(files);
    expect(await allOf(await opened('t'))).toEqual(before as never);
  }
});

test('how its letters are written can stand beside the file only', async () => {
  using live = new Live("PRAGMA encoding = 'UTF-16le'", 'CREATE TABLE t (a)');
  live.run("INSERT INTO t VALUES ('é漢')");
  await isAlike(live.files(), live.db);
});

test('one that was begun anew holds changes from before after its end: they do not count', async () => {
  using live = new Live('CREATE TABLE t (a TEXT)', rows('a', 100));
  live.run('PRAGMA wal_checkpoint(RESTART)', "UPDATE t SET a = 'new' WHERE rowid = 1");
  const files = live.files();
  expect(files[WAL]?.length).toBeGreaterThan(20 * FRAME);
  await isAlike(files, live.db);
});

test('it is read up to the first change that is not whole', async () => {
  using live = new Live('CREATE TABLE t (a TEXT)', "INSERT INTO t VALUES ('one')");
  const first = live.files()[WAL]?.length ?? 0;
  live.run("INSERT INTO t VALUES ('two')");
  const files = live.files();
  const wal = files[WAL] ?? new Uint8Array();
  const shown = async (bytes: Uint8Array): Promise<unknown> => {
    const { open } = await reading({ ...files, [WAL]: bytes });
    return textsOf(await open('t'));
  };
  const flipped = (at: number): Uint8Array => {
    const out = new Uint8Array(wal);
    out[at] = (out[at] ?? 0) ^ 1;
    return out;
  };
  expect(await shown(wal)).toEqual([['one'], ['two']]);
  expect(await shown(new Uint8Array(wal).slice(0, -1))).toEqual([['one']]);
  // In its number, its salt, its sum and its page.
  for (const at of [3, 8, 16, 24, 4000])
    expect(await shown(flipped(first + at))).toEqual([['one']]);
  // Nothing of it counts when its own first bytes are not as they were written.
  for (const at of [0, 12, 24]) {
    const { names } = await reading({ ...files, [WAL]: flipped(at) });
    expect(names).toEqual([]);
  }
  expect((await reading({ ...files, [WAL]: new Uint8Array(20) })).names).toEqual([]);
  expect((await reading({ ...files, [WAL]: new Uint8Array() })).names).toEqual([]);
});

/** As a machine writes it whose numbers begin with their other end, or with another page size. */
const resummed = (wal: Uint8Array, change: (data: DataView) => void, isLittle: boolean) => {
  const out = new Uint8Array(wal);
  const data = new DataView(out.buffer);
  change(data);
  let [a, b] = [0, 0];
  const add = (from: number, to: number): void => {
    for (let at = from; at < to; at += 8) {
      a = (a + data.getUint32(at, isLittle) + b) >>> 0;
      b = (b + data.getUint32(at + 4, isLittle) + a) >>> 0;
    }
  };
  const put = (at: number): void => {
    data.setUint32(at, a);
    data.setUint32(at + 4, b);
  };
  add(0, 24);
  put(24);
  for (let at = 32; at < out.length; at += FRAME) {
    add(at, at + 8);
    add(at + 24, at + FRAME);
    put(at + 16);
  }
  return out;
};

test('one of a machine of the other kind is read; one that is not of this file is refused', async () => {
  using live = new Live('CREATE TABLE t (a TEXT)', rows('a', 30));
  const files = live.files();
  const wal = files[WAL] ?? new Uint8Array();
  const other = resummed(wal, (data) => data.setUint32(0, 0x377f0683), false);
  await isAlike({ ...files, [WAL]: other }, live.db);
  for (const [at, value] of [
    [4, 3_007_001],
    [8, 8192],
  ] as const) {
    const wrong = resummed(wal, (data) => data.setUint32(at, value), true);
    expect(await whyNot(reading({ ...files, [WAL]: wrong }))).toBe('broken');
  }
});

test('a large one is not read, and the rows say so; a large one that is mostly old is', async () => {
  using live = new Live('CREATE TABLE t (a)', "INSERT INTO t VALUES ('old')");
  live.run('PRAGMA wal_checkpoint(TRUNCATE)');
  live.run("UPDATE t SET a = 'new'", 'CREATE TABLE big (a)');
  live.run('INSERT INTO big VALUES (zeroblob(17000000))');
  const { open, names, asked } = await reading(live.files());
  const table = await open('t');
  expect([names, await textsOf(table)]).toEqual([['t'], [['old']]]);
  const note =
    'What was written last is not shown here. It stands in app.db-wal, which is larger than the 16 MB that are read of it.';
  expect(table.note).toBe(note);
  expect(asked.reduce((sum, { length }) => sum + length, 0)).toBeLessThan(1_000_000);

  live.run('PRAGMA wal_checkpoint(RESTART)', "UPDATE t SET a = 'newer'");
  const files = live.files();
  expect(files[WAL]?.length).toBeGreaterThan(17_000_000);
  const again = await reading(files);
  const newer = await again.open('t');
  expect([await textsOf(newer), newer.note]).toEqual([[['newer']], undefined]);
  expect(again.asked.reduce((sum, { length }) => sum + length, 0)).toBeLessThan(2_000_000);
});

test('a file with nothing in it but what is not read says that much', async () => {
  using live = new Live('CREATE TABLE big (a)', 'INSERT INTO big VALUES (zeroblob(17000000))');
  const { book } = await reading(live.files());
  const table = await book[0]?.open();
  expect([book.length, table?.columns, table?.size, table?.more]).toEqual([1, [], 0, true]);
  expect(await table?.rows(0, 0)).toEqual([]);
  expect(table?.note).toContain('app.db-wal');
});

/** Another file each time it is asked for, and at last the same. */
const turning = (path: string, turns: readonly Uint8Array[]): Record<string, Uint8Array> => {
  let turn = 0;
  return Object.defineProperty({}, path, {
    enumerable: true,
    get: () => {
      const now = turns[Math.min(turn, turns.length - 1)];
      turn += 1;
      return now;
    },
  });
};

test('it grows while it is read: what was read holds, up to where it was', async () => {
  using live = new Live('CREATE TABLE t (a TEXT)', rows('a', 400));
  const before = live.files();
  const old = bySqlite(live.db, 't');
  live.run("UPDATE t SET a = 'x' WHERE rowid = 400");
  const after = live.files();
  const files = turning(WAL, [before[WAL], before[WAL], after[WAL]] as Uint8Array[]);
  Object.defineProperty(files, FILE, { value: before[FILE] });
  const { open } = await reading(files);
  expect(await allOf(await open('t'))).toEqual(old as never);

  // One that never holds still is not waited for.
  let length = before[WAL]?.length ?? 0;
  const restless = Object.defineProperty({ [FILE]: before[FILE] }, WAL, {
    get: () => {
      length += 1;
      return Buffer.concat([before[WAL] ?? new Uint8Array(), Buffer.alloc(length)]);
    },
  }) as Record<string, Uint8Array>;
  expect(await whyNot(reading(restless))).toBe('changed');
});

test('SQLite takes it over while it is read: the file is another one then', async () => {
  using live = new Live('CREATE TABLE t (a TEXT)', rows('a', 3));
  const before = live.files();
  live.run('PRAGMA wal_checkpoint(TRUNCATE)');
  const after = live.files();
  const files = turning(FILE, [before[FILE], after[FILE]] as Uint8Array[]);
  Object.defineProperty(files, WAL, { value: after[WAL] });
  expect(await whyNot(reading(files))).toBe('changed');
});

test('a file beside it that may not be read is not passed over', async () => {
  using live = new Live('CREATE TABLE t (a)');
  const files = live.files();
  const { stage } = (await import('../testing/file')).aStage(FILE, files);
  const { sqliteBook } = await import('./sqlite');
  const { Source } = await import('../source');
  const { Lane } = await import('../lane');
  const why = { code: 'not_allowed', message: 'You may not.' } as const;
  for (const kept of [WAL, `${FILE}-journal`]) {
    const source = new Source(FILE, {
      read: async (path, part) => {
        if (path === kept) return { why };
        const bytes = files[path] ?? new Uint8Array();
        const text = Buffer.from(bytes.slice(part.at, part.at + part.length)).toString('base64');
        return { bytes: text, size: bytes.length, stamp: '1' };
      },
      signal: stage.signal,
      lane: new Lane(),
    });
    expect([kept, await whyNot(sqliteBook({ ...stage, source }))]).toEqual([kept, 'not_allowed']);
  }
});
