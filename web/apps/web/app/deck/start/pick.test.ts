import { describe, expect, test } from 'bun:test';
import { box, session, vitals } from '../stage/scene';
import {
  byFreedom,
  cloneable,
  findDirs,
  firstTarget,
  loadOf,
  nameOf,
  readLast,
  repoOf,
  writeLast,
} from './pick';

const NOW = 1_000_000;
const works = (id: string, at: string, state: 'working' | 'queued' | 'done' = 'working') =>
  session('r', id, at, NOW, { state });
const dir = (name: string, usedAt: number) => ({
  path: `/home/me/workspace/${name}`,
  name,
  branch: 'main',
  usedAt,
});

describe('the freest server', () => {
  const order = (loads: Parameters<typeof byFreedom>[0]) =>
    byFreedom(loads).map((load) => load.box.name);

  test('has a place, then fewer tasks, then more room', () => {
    const sessions = [works('1', 'full'), works('2', 'full'), works('3', 'one')];
    const load = (name: string, cpu: number) =>
      loadOf(box('r', name, NOW, 0), sessions, vitals(NOW, cpu, 40, 40));
    expect(order([load('full', 1), load('one', 1), load('busy', 90), load('calm', 5)])).toEqual([
      'calm',
      'busy',
      'one',
      'full',
    ]);
  });

  test('a queue means no place, a finished task takes none, no measure is in the middle', () => {
    const it = box('r', 'a', NOW, 0);
    expect(loadOf(it, [works('1', 'a', 'queued')], undefined)).toMatchObject({
      hasPlace: false,
      queued: 1,
      cpu: null,
      mem: null,
    });
    expect(loadOf(it, [works('1', 'a', 'done')], undefined)).toMatchObject({
      tasks: 0,
      hasPlace: true,
    });
    const calm = loadOf(box('r', 'calm', NOW, 0), [], vitals(NOW, 5, 5, 5));
    const hot = loadOf(box('r', 'hot', NOW, 0), [], vitals(NOW, 95, 95, 5));
    expect(order([hot, loadOf(it, [], undefined), calm])).toEqual(['calm', 'a', 'hot']);
  });
});

describe('folders', () => {
  const dirs = [
    dir('acme/api', 30),
    dir('acme/shop', 20),
    dir('octo/shop-api', 40),
    dir('notes', 10),
  ];

  test('by last use, and those that begin with the word first', () => {
    expect(findDirs(dirs, '').map((each) => each.name)).toEqual([
      'octo/shop-api',
      'acme/api',
      'acme/shop',
      'notes',
    ]);
    expect(findDirs(dirs, 'api').map((each) => each.name)).toEqual(['acme/api', 'octo/shop-api']);
    expect(findDirs(dirs, 'shop ac').map((each) => each.name)).toEqual(['acme/shop']);
    expect(findDirs(dirs, 'https://github.com/acme/shop').map((each) => each.name)).toEqual([
      'acme/shop',
    ]);
    expect(findDirs(dirs, 'zzz')).toEqual([]);
  });

  test('a repository is read out of whatever was pasted', () => {
    for (const text of [
      'acme/shop',
      ' https://github.com/acme/shop.git ',
      'git@github.com:acme/shop.git',
      'github.com/acme/shop/',
    ]) {
      expect(repoOf(text)).toBe('acme/shop');
    }
    for (const text of ['', 'shop', 'a/b/c', '../etc', 'https://example.com/a/b', '-x/y']) {
      expect(repoOf(text)).toBeUndefined();
    }
  });

  test('one that is there is not cloned again', () => {
    expect(cloneable(dirs, 'Acme/Shop')).toBeUndefined();
    expect(cloneable(dirs, 'acme/web')).toBe('acme/web');
    expect(cloneable(dirs, 'web')).toBeUndefined();
  });

  test('begins with the one asked for, then that of last time, then the newest', () => {
    const name = (...given: Parameters<typeof firstTarget>) => {
      const target = firstTarget(...given);
      return target === undefined ? undefined : `${target.is} ${nameOf(target)}`;
    };
    expect(name(dirs, '/home/me/workspace/notes', 'acme/shop')).toBe('dir notes');
    expect(name(dirs, undefined, 'acme/shop')).toBe('dir acme/shop');
    expect(name(dirs, undefined, 'acme/web')).toBe('clone acme/web');
    expect(name(dirs, undefined, 'elsewhere')).toBe('dir octo/shop-api');
    expect(name([], undefined, undefined)).toBeUndefined();
  });
});

describe('last time', () => {
  test('is remembered', () => {
    const all = new Map<string, string>();
    const store = () => ({
      getItem: (key: string) => all.get(key) ?? null,
      setItem: (key: string, value: string) => void all.set(key, value),
    });
    expect(readLast(store)).toEqual({});
    writeLast(store, { box: 'r/1', folder: 'acme/shop' });
    expect(readLast(store)).toMatchObject({ box: 'r/1', folder: 'acme/shop' });
    all.set('lol.start', '{"box":7,"model":"m"}');
    expect(readLast(store)).toMatchObject({ box: undefined, model: 'm' });
    all.set('lol.start', 'null');
    expect(readLast(store)).toEqual({ box: undefined, folder: undefined, model: undefined });
  });

  test('or not, where a browser keeps nothing', () => {
    const shut = (): never => {
      throw new DOMException('no', 'SecurityError');
    };
    expect(readLast(shut)).toEqual({});
    expect(() => writeLast(shut, {})).not.toThrow();
  });
});
