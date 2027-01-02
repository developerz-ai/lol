// What a page may ask about files: bounded, and checked before a server hears of it.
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

test('a part of a text is asked for by a line or as its end, and by nothing else', async () => {
  await using world = await makeWorld();
  const page = await world.page();
  const { id: box } = await page.ask('box.add', { host: '203.0.113.7', port: 22, user: 'root' });
  const before = world.ssh.at(box).calls.length;
  await page.ask('files.read', { box, path: '/w/a' });
  for (const near of [1, 42, 'end'] as const)
    await page.ask('files.read', { box, path: '/w/a', near });
  expect(world.ssh.at(box).calls.slice(before)).toEqual([
    ...['files.read "/w/a"', 'files.read "/w/a" 1', 'files.read "/w/a" 42'],
    'files.read "/w/a" "end"',
  ]);
  for (const near of [0, 1.5, -3, 'begin', '$(id)']) {
    const refused = await page.refused('files.read', { box, path: '/w/a', near } as never);
    expect(refused.code).toBe('invalid');
  }
  expect(world.ssh.at(box).calls).toHaveLength(before + 4);
});

test('a page counts through one large text at a time, and the first part of another waits for none', async () => {
  await using world = await makeWorld();
  const page = await world.page();
  const { id: box } = await page.ask('box.add', { host: '203.0.113.7', port: 22, user: 'root' });
  const host = world.ssh.at(box);
  const { promise, resolve } = Promise.withResolvers<void>();
  host.search = () => promise.then(() => ({ lines: [], more: false }));
  const seen = { line: 7, from: 90, to: 180, stamp: 'a'.repeat(64) };
  const reads = () => host.calls.filter((call) => call.startsWith('files.read'));
  const all = [
    page.ask('files.search', { box, dir: '/w', text: 'a' }),
    page.ask('files.read', { box, path: '/w/a', near: 'end', seen }),
    page.ask('files.read', { box, path: '/w/a', near: 42 }),
  ];
  await page.ask('files.read', { box, path: '/w/a', near: 1 });
  await page.ask('files.read', { box, path: '/w/b' });
  expect(reads()).toEqual(['files.read "/w/a" 1', 'files.read "/w/b"']);
  resolve();
  await Promise.all(all);
  expect(reads().slice(2)).toEqual([
    `files.read "/w/a" "end" ${JSON.stringify(seen)}`,
    'files.read "/w/a" 42',
  ]);
  for (const wrong of [{ line: 0 }, { from: -1 }, { to: 2 ** 40 }, { stamp: '$(id)' }]) {
    const asked = { box, path: '/w/a', near: 'end', seen: { ...seen, ...wrong } } as const;
    expect((await page.refused('files.read', asked)).code).toBe('invalid');
  }
});

test('what is done to a file is done on the server that was named', async () => {
  await using world = await makeWorld();
  const page = await world.page();
  const { id: box } = await page.ask('box.add', { host: '203.0.113.7', port: 22, user: 'root' });
  const before = world.ssh.at(box).calls.length;
  expect(await page.ask('files.before', { box, path: '/w/a' })).toEqual({ text: null });
  expect(await page.ask('files.make', { box, path: '/w/a', kind: 'dir' })).toBeNull();
  expect(await page.ask('files.move', { box, from: '/w/a', to: '/w/b' })).toBeNull();
  expect(await page.ask('files.delete', { box, path: '/w/b', kind: 'dir' })).toBeNull();
  expect(await page.ask('files.delete', { box, path: '/w/c', kind: 'file', seen: 5 })).toBeNull();
  const seen = ['0'.repeat(64), 1_800_000_000_123, null] as const;
  for (const one of seen) {
    expect(await page.ask('files.restore', { box, path: '/w/a', seen: one })).toBeNull();
  }
  const told = { box, path: '/w/a', seen: null, isStagedToo: true };
  expect(await page.ask('files.restore', told)).toBeNull();
  expect(await page.ask('repo.pr', { box, dir: '/w', branch: 'main' })).toBeNull();
  expect(world.ssh.at(box).calls.slice(before)).toEqual([
    ...['files.before "/w/a"', 'files.make "/w/a" "dir"', 'files.move "/w/a" "/w/b"'],
    'files.delete "/w/b" "dir"',
    'files.delete "/w/c" "file" 5',
    ...seen.map((one) => `files.restore "/w/a" ${JSON.stringify(one)}`),
    'files.restore "/w/a" null true',
    'pr "/w" "main"',
  ]);
  // A page that does not say what it has seen is one of before, and nothing is done for it.
  for (const wrong of [{}, { seen: 'x' }, { seen: -1 }, { seen: 0.5 }]) {
    const refused = await page.refused('files.restore', { box, path: '/w/a', ...wrong });
    expect(refused.code).toBe('invalid');
  }
  expect((await page.refused('files.delete', { box, path: '/w/b' })).code).toBe('invalid');
  expect(world.ssh.at(box).calls).toHaveLength(before + 10);
});

test('one line of text is looked for, and what is none is told in plain words', async () => {
  await using world = await makeWorld();
  const page = await world.page();
  const { id: box } = await page.ask('box.add', { host: '203.0.113.7', port: 22, user: 'root' });
  const before = world.ssh.at(box).calls.length;
  for (const text of ['', 'a\nb', 'a\rb', 'a\0b', 'a'.repeat(1001)]) {
    expect(await page.refused('files.search', { box, dir: '/w', text })).toEqual({
      code: 'invalid',
      message: 'What is looked for is one line of text, up to 1000 characters.',
    });
  }
  const { code } = await page.refused('files.make', { box, path: '/w/a', kind: 'pipe' });
  expect(code).toBe('invalid');
  expect(world.ssh.at(box).calls).toHaveLength(before);
  const wanted = { text: ' a ', isCase: true, isWord: false, isPattern: true };
  await page.ask('files.search', { box, dir: '/w', ...wanted });
  expect(world.ssh.at(box).calls.at(-1)).toBe(`files.search "/w" ${JSON.stringify(wanted)}`);
});

test('a page that searches on and on has one search at a time, and the small still goes', async () => {
  await using world = await makeWorld();
  const page = await world.page();
  const { id: box } = await page.ask('box.add', { host: '203.0.113.7', port: 22, user: 'root' });
  const host = world.ssh.at(box);
  const { promise, resolve } = Promise.withResolvers<void>();
  let [running, most] = [0, 0];
  host.search = async () => {
    running += 1;
    most = Math.max(most, running);
    await promise;
    running -= 1;
    return { lines: [], more: false };
  };
  const all = Array.from({ length: 10 }, () =>
    page.ask('files.search', { box, dir: '/w', text: 'a' }),
  );
  const last = page.ask('files.before', { box, path: '/w/a' });
  await page.ask('files.changed', { box, dir: '/w' });
  expect(host.calls.filter((call) => call.startsWith('files.search'))).toHaveLength(1);
  resolve();
  expect(await Promise.all(all)).toHaveLength(10);
  await last;
  expect(most).toBe(1);
});
