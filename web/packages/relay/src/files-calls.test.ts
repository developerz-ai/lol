// What a page may ask about paths: bounded, and checked before a server hears of it.
import { expect, test } from 'bun:test';
import { MOST_FIND_DIRS, MOST_FIND_PATHS } from '@web/protocol';
import { makeWorld } from './testing/world';

test('paths are looked up and names are read on the server that was named', async () => {
  await using world = await makeWorld();
  const page = await world.page();
  const { id } = await page.ask('box.add', { host: '203.0.113.7', port: 22, user: 'root' });
  const asked = { box: id, dirs: ['/w'], paths: ['a.ts', 'b/c.ts'] };
  expect(await page.ask('files.find', asked)).toEqual([null, null]);
  expect(await page.ask('files.names', { box: id, dir: '/w' })).toEqual({ names: [], more: false });
  expect(world.ssh.at(id).calls.slice(-2)).toEqual([
    'files.find ["/w"] ["a.ts","b/c.ts"]',
    'files.names "/w"',
  ]);
});

test('too many paths at once, or one without an end, are refused and go nowhere', async () => {
  await using world = await makeWorld();
  const page = await world.page();
  const { id } = await page.ask('box.add', { host: '203.0.113.7', port: 22, user: 'root' });
  const before = world.ssh.at(id).calls.length;
  const many = (count: number): readonly string[] => Array.from({ length: count }, () => '/w');
  for (const wrong of [
    { dirs: [], paths: many(MOST_FIND_PATHS + 1) },
    { dirs: many(MOST_FIND_DIRS + 1), paths: [] },
    { dirs: [], paths: ['a'.repeat(4097)] },
    { dirs: [], paths: [''] },
  ]) {
    expect((await page.refused('files.find', { box: id, ...wrong })).code).toBe('invalid');
  }
  expect(world.ssh.at(id).calls).toHaveLength(before);
  expect(await page.ask('files.find', { box: id, dirs: [], paths: many(MOST_FIND_PATHS) })).toEqual(
    many(MOST_FIND_PATHS).map(() => null),
  );
});
