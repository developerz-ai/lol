import { Database } from 'bun:sqlite';
import { afterEach, expect, test } from 'bun:test';
import { mkdtemp, rm } from 'node:fs/promises';
import { tmpdir } from 'node:os';
import { join } from 'node:path';
import { database, orders } from './rows';

const dirs: string[] = [];
afterEach(async () => {
  for (const dir of dirs.splice(0)) await rm(dir, { recursive: true, force: true });
});

/** What SQLite itself finds in these files. */
const opened = async (files: Readonly<Record<string, Uint8Array>>) => {
  const dir = await mkdtemp(join(tmpdir(), 'samples-'));
  dirs.push(dir);
  for (const [name, bytes] of Object.entries(files)) await Bun.write(join(dir, name), bytes);
  using db = new Database(join(dir, 'app.sqlite'));
  const one = (question: string): unknown => Object.values(db.query(question).get() ?? {})[0];
  return {
    sound: one('pragma integrity_check'),
    tables: one(`select group_concat(name) from sqlite_schema where type = 'table'`),
    orders: one('select count(*) from orders'),
    last: one('select note from orders order by id desc'),
    refunds: one('select count(*) from refunds'),
    nothing: one('select count(*) from refunds where reason is null'),
    picture: one('select length(picture) from labels'),
  };
};

test('the last rows of the database stand only in the file beside it, and one was never finished', async () => {
  const files = database();
  const base = { sound: 'ok', tables: 'customers,orders,refunds,labels', nothing: 7 };
  expect(await opened({ 'app.sqlite': files['app.sqlite'] })).toMatchObject({
    ...base,
    orders: 20_000,
    refunds: 36,
  });
  const all = await opened(files);
  expect(all).toMatchObject({ ...base, orders: 20_003, refunds: 37, last: 'Came in a minute ago' });
  // It goes on in other pages.
  expect(Number(all.picture)).toBeGreaterThan(4096);
  expect(Buffer.from(files['app.sqlite-wal']).includes('Never finished')).toBe(true);
});

test('a file beside it that was damaged on its way holds nothing for SQLite', async () => {
  const files = database();
  const cut = files['app.sqlite-wal'].slice();
  cut.set([1], 32 + 24 + 100);
  expect(await opened({ ...files, 'app.sqlite-wal': cut })).toMatchObject({ orders: 20_000 });
});

test('the orders have fields with commas, quotes and line breaks, and one empty column', () => {
  const text = new TextDecoder().decode(orders());
  const fields = [...text.matchAll(/("(?:[^"]|"")*"|[^",\n]*)([,\n])/g)];
  const rows: string[][] = [[]];
  for (const [, field = '', end] of fields) {
    rows.at(-1)?.push(field.startsWith('"') ? field.slice(1, -1).replaceAll('""', '"') : field);
    if (end === '\n') rows.push([]);
  }
  expect(rows.pop()).toEqual([]);
  const [head = [], ...all] = rows;
  expect(head.join(' ')).toBe('order day city item amount price coupon note');
  expect(all).toHaveLength(5000);
  expect(all.filter((row) => row.length !== 8)).toEqual([]);
  expect(all.filter((row) => row[6] !== '')).toEqual([]);
  for (const part of ['Mug, blue', 'Shelf 24" oak']) {
    expect(all.some((row) => row[3] === part)).toBe(true);
  }
  expect(all.some((row) => row[7]?.includes('door.\nThe bell'))).toBe(true);
  expect(all.at(-1)?.[0]).toBe('6000');
});
