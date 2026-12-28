import { expect, test } from '@ultimat3/testing';
import {
  allOf,
  bookBy,
  bySqlite,
  FILE,
  isAlike,
  Live,
  reading,
  textsOf,
  whyNot,
} from '../../../../../test/database-file';
import type { LookProps } from '../contract';
import { answering } from '../testing/file';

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
  const why = { code: 'not_allowed', message: 'You may not.' } as const;
  for (const kept of [WAL, `${FILE}-journal`]) {
    const { read } = answering(files);
    const refusing: LookProps['read'] = async (path, part) =>
      path === kept ? { why } : read(path, part);
    expect([kept, await whyNot(bookBy(FILE, refusing))]).toEqual([kept, 'not_allowed']);
  }
});

test('behind a link the newest rows are those beside the real file', async () => {
  using live = new Live('CREATE TABLE t (a)', "INSERT INTO t VALUES ('old')");
  live.run('PRAGMA wal_checkpoint(TRUNCATE)', "UPDATE t SET a = 'new'");
  const files = live.files();
  const link = '/srv/app/current.db';
  const { read, asked } = answering({ ...files, [link]: files[FILE] ?? '' });
  const saying: LookProps['read'] = async (path, part) => {
    const got = await read(path, part);
    return path === link && !('why' in got) ? { ...got, path: FILE } : got;
  };
  const texts = async (by: LookProps['read']): Promise<unknown> => {
    const [leaf] = await bookBy(link, by);
    return leaf && textsOf(await leaf.open());
  };
  expect(await texts(saying)).toEqual([['new']]);
  const names = [...new Set(asked.map(({ path }) => path))];
  expect(names.toSorted()).toEqual([WAL, `${FILE}-journal`, link].toSorted());
  // An older relay does not say where it is, and nobody here can know.
  expect(await texts(read)).toEqual([['old']]);
});

/** Other files each time that this path was asked for so often, one after the other and round again. */
const versions = (
  path: string,
  all: readonly Readonly<Record<string, Uint8Array>>[],
  every: number,
  first = every,
): LookProps['read'] => {
  let asked = 0;
  return async (name, { stamp, ...part }) => {
    if (name === path) asked += 1;
    const turn = asked <= first ? 0 : 1 + Math.floor((asked - first - 1) / every);
    const files = all[turn % all.length] ?? {};
    const got = await answering(files).read(name, part);
    // The other files stay as they are.
    const now = name === path ? String(turn) : 'same';
    if ('why' in got) return got;
    if (stamp !== undefined && stamp !== now) {
      return { why: { code: 'changed', message: 'It is another one.' } };
    }
    return { ...got, stamp: now };
  };
};

const LOG = `WITH RECURSIVE n (i) AS (SELECT 1 UNION ALL SELECT i + 1 FROM n WHERE i < 1000)
  INSERT INTO log SELECT replace(hex(zeroblob(600)), '0', 'x') FROM n`;

test('one that is begun anew while it is read is read anew, and never half of each', async () => {
  using live = new Live('CREATE TABLE t (a)', 'CREATE TABLE log (a)', 'INSERT INTO t VALUES (100)');
  // What must not be lost stands after the first megabyte of it.
  live.run(LOG, 'UPDATE t SET a = 0', LOG, 'PRAGMA wal_checkpoint(PASSIVE)');
  const before = live.files();
  live.run(LOG);
  const after = live.files();
  // SQLite had taken all of it over, so nothing but this file is another one.
  expect(Buffer.compare(before[FILE] ?? new Uint8Array(), after[FILE] ?? new Uint8Array())).toBe(0);
  expect(before[WAL]?.length).toBeGreaterThan(2_000_000);

  const sizes = new Set<number>();
  for (let first = 0; first < 24; first += 1) {
    const [t, log] = await bookBy(FILE, versions(WAL, [before, after], Infinity, first));
    const rows = t && (await textsOf(await t.open()));
    expect([first, rows]).toEqual([first, [['0']]]);
    sizes.add((await log?.open())?.size ?? 0);
  }
  expect([...sizes].toSorted()).toEqual([2000, 3000]);
});

test('one that is begun anew each time is not waited for, and one that is gone is not missed', async () => {
  using live = new Live('CREATE TABLE t (a)', 'CREATE TABLE log (a)', LOG);
  const turns = [live.files()];
  for (let turn = 0; turn < 2; turn += 1) {
    live.run('PRAGMA wal_checkpoint(RESTART)', LOG);
    turns.push({ ...live.files(), [FILE]: turns[0]?.[FILE] ?? new Uint8Array() });
  }
  const restless = versions(WAL, turns, 3);
  let asked = 0;
  const counted: LookProps['read'] = (path, part) => {
    asked += 1;
    return restless(path, part);
  };
  expect(await whyNot(bookBy(FILE, counted))).toBe('changed');
  expect(asked).toBeLessThan(40);

  // Whoever had it open has closed it, and all of it is in the file now.
  const [first] = turns;
  live.run('PRAGMA wal_checkpoint(TRUNCATE)', 'PRAGMA journal_mode = DELETE');
  const last = live.files();
  expect(Object.keys(last)).toEqual([FILE]);
  const closing = versions(WAL, [first ?? {}, last], Infinity, 3);
  let isGone = false;
  const read: LookProps['read'] = async (path, part) => {
    const got = await closing(path, part);
    if (path === WAL && 'why' in got) isGone = true;
    return path === FILE && isGone ? answering(last).read(path, part) : got;
  };
  expect(await whyNot(bookBy(FILE, read))).toBe('changed');
});
