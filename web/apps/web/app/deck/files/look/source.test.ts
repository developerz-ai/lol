import { expect, test } from '@ultimat3/testing';
import type { LookProps } from './contract';
import { because, codeIn, toldIn } from './errors';
import { Lane } from './lane';
import { Source } from './source';
import { answering, aSource } from './testing/file';

const why = (promise: Promise<unknown>): Promise<string | undefined> =>
  promise.then(() => 'it worked', codeIn);

const LARGE = Uint8Array.from({ length: 700_000 }, (_, at) => at % 251);

test('the first bytes come with the size, and are asked for once', async () => {
  const { source, asked } = aSource('/srv/a.txt', { '/srv/a.txt': 'hello' });
  expect([await source.size(), source.name]).toEqual([5, 'a.txt']);
  expect(await source.head()).toEqual(new TextEncoder().encode('hello'));
  expect(await source.read(1, 3)).toEqual(new TextEncoder().encode('ell'));
  expect(await source.read(3, 100)).toHaveLength(2);
  expect(await source.read(50, 10)).toHaveLength(0);
  expect(asked).toHaveLength(1);
});

test('behind a link it says where the file really is, and without one where it was asked for', async () => {
  const { read, asked } = answering({ '/app/a.db': LARGE, '/b.db': 'x' });
  const linked: LookProps['read'] = async (path, part) => {
    const got = await read(path, part);
    return path === '/b.db' || part.at > 0 ? got : { ...got, path: '/data/a.db' };
  };
  const { signal } = new AbortController();
  const source = new Source('/app/a.db', { read: linked, lane: new Lane(), signal });
  await source.read(50_000, 10);
  expect([await source.real(), source.path]).toEqual(['/data/a.db', '/app/a.db']);
  expect(asked.map(({ path }) => path)).toEqual(['/app/a.db', '/app/a.db']);
  expect(await source.at('/b.db').real()).toBe('/b.db');
});

test('a large file comes in parts, each of the file of the first one', async () => {
  const { source, asked } = aSource('/a.bin', { '/a.bin': LARGE });
  const seen: number[] = [];
  expect(await source.whole(1e6, (got, of) => seen.push(got / of))).toEqual(LARGE);
  expect(seen).toEqual([1]);
  expect(asked.length).toBeGreaterThan(3);
  expect(asked.slice(1).every(({ stamp }) => stamp === String(LARGE.length))).toBe(true);
  expect(Math.max(...asked.map(({ length }) => length))).toBeLessThanOrEqual(256 * 1024);
  const blob = await source.blob(1e6, 'text/plain');
  expect([blob.type.split(';')[0], await blob.bytes()]).toEqual(['text/plain', LARGE]);
  expect(await source.read(600_000, 200_000)).toEqual(LARGE.slice(600_000));
});

test('one that is too large is not begun', async () => {
  const { source, asked } = aSource('/a.bin', { '/a.bin': LARGE });
  expect(await why(source.whole(600_000))).toBe('tooBig');
  expect(await why(source.blob(600_000, ''))).toBe('tooBig');
  expect(asked).toHaveLength(1);
  expect(toldIn(await source.whole(1024 ** 2 / 2).catch((error: unknown) => error)).vars).toEqual({
    most: '512 KB',
  });
});

test('a file that is another one meanwhile, or shorter, is refused', async () => {
  const files = { '/a.bin': LARGE };
  const { source } = aSource('/a.bin', files);
  await source.size();
  files['/a.bin'] = LARGE.slice(1);
  expect(await why(source.read(0, 100_000))).toBe('changed');

  const { read } = answering({ '/a.bin': LARGE });
  const short: LookProps['read'] = async (path, part) =>
    read(path, part.at === 0 ? part : { ...part, length: part.length - 1 });
  const lane = new Lane();
  const cut = new Source('/a.bin', { read: short, lane, signal: new AbortController().signal });
  expect(await why(cut.read(1000, 100_000))).toBe('changed');
});

test('whether it is still the same file is asked without a byte of it', async () => {
  const files: Record<string, string> = { '/a': 'one' };
  const { source, asked } = aSource('/a', files);
  await source.hold();
  expect(asked.at(-1)).toEqual({ path: '/a', at: 0, length: 0, stamp: '3' });
  files['/a'] = 'another';
  expect(await source.hold().then(() => undefined, codeIn)).toBe('changed');
  expect(asked).toHaveLength(3);
});

test('when one part fails no other is asked for', async () => {
  const { read, asked } = answering({ '/a.bin': LARGE });
  const short: LookProps['read'] = async (path, part) =>
    read(path, asked.length === 1 ? { ...part, length: part.length - 1 } : part);
  const { signal } = new AbortController();
  const source = new Source('/a.bin', { read: short, lane: new Lane(), signal });
  await source.size();
  expect(await why(source.read(0, 700_000))).toBe('changed');
  await Bun.sleep(5);
  // The first bytes, the short one, and the one that was on its way beside it.
  expect(asked).toHaveLength(3);
});

test('a line that was cut is asked again, a file that is not there is not', async () => {
  const { read } = answering({ '/a': 'there' });
  const waits: number[] = [];
  const failing = (codes: string[]) => {
    const asks: LookProps['read'] = async (path, part) => {
      const code = codes.shift();
      return code === undefined ? read(path, part) : { why: { code, message: code } };
    };
    return new Source('/a', {
      read: asks,
      lane: new Lane(),
      signal: new AbortController().signal,
      wait: async (ms) => waits.push(ms),
    });
  };
  expect(await failing(['interrupted', 'offline']).size()).toBe(5);
  expect(waits).toEqual([1000, 2000]);
  expect(await why(failing(Array(9).fill('busy')).size())).toBe('busy');
  expect(await why(failing(['forbidden']).size())).toBe('forbidden');
  // A relay from before the viewers does not know the call.
  expect(await why(failing(['invalid']).size())).toBe('oldRelay');
});

test('nothing is asked for once the window is closed', async () => {
  const closing = new AbortController();
  const { source, asked } = aSource('/a.bin', { '/a.bin': LARGE }, closing.signal);
  await source.size();
  const reading = source.whole(1e6);
  closing.abort();
  expect(await reading.catch((error: Error) => error.name)).toBe('AbortError');
  const soFar = asked.length;
  expect(soFar).toBeLessThan(4);
  await Bun.sleep(5);
  expect(asked).toHaveLength(soFar);
});

test('a file beside it is found from its folder', async () => {
  const { source } = aSource('/srv/models/a.gltf', {
    '/srv/models/a.gltf': '',
    '/srv/tex/wood.png': 'wood',
    '/up.bin': 'up',
  });
  expect(await source.beside('./../tex//wood.png').size()).toBe(4);
  expect(source.beside('../../../../up.bin').path).toBe('/up.bin');
});

test('what a viewer threw for a reason of its own is said, anything else is a broken file', () => {
  expect(toldIn(because('locked'))).toEqual({ reason: 'locked' });
  expect(toldIn(new RangeError('x'))).toEqual({ reason: 'broken' });
  expect(because('locked').message).toContain('locked');
});
