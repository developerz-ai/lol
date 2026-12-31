import { afterAll, afterEach, expect, test } from 'bun:test';
import { freshPlace, MOST_SEEN, shown, unfold } from './moves';
import { between, isUnder } from './paths';
import { dropPlaces, keepPlace, MOST_PLACES, placeFor, texts } from './places';

const own = Object.getOwnPropertyDescriptor(globalThis, 'sessionStorage');
const tab = new Map<string, string>();
const storage = (more: object = {}): void => {
  Object.defineProperty(globalThis, 'sessionStorage', {
    configurable: true,
    value: {
      getItem: (key: string) => tab.get(key) ?? null,
      setItem: (key: string, value: string) => void tab.set(key, value),
      ...more,
    },
  });
};
storage();
afterEach(() => {
  tab.clear();
  storage();
});
afterAll(() => {
  if (own === undefined) Reflect.deleteProperty(globalThis, 'sessionStorage');
  else Object.defineProperty(globalThis, 'sessionStorage', own);
});

const DIR = '/w/shop';
const at = (path: string, more: object = {}) =>
  ({ path, kind: 'file', root: DIR, line: undefined, ...more }) as const;

test('each terminal has its own, by the folder it was in, and none begins with what is empty', () => {
  const fresh = placeFor('r/1', DIR, undefined);
  expect(fresh).toEqual(freshPlace(DIR));
  const left = { ...shown(fresh, `${DIR}/src/a.ts`), scroll: 40, typed: 'a.t' };
  keepPlace('r/1', DIR, left);
  expect(placeFor('r/1', DIR, undefined)).toEqual(left);
  expect(placeFor('r/2', DIR, undefined)).toEqual(fresh);
  expect(placeFor('r/1', '/w/docs', undefined).seen).toEqual([]);
  expect(left.unfolded).toEqual([`${DIR}/src`]);
  // Never a letter of what is in a file.
  texts.keep('r/box', `${DIR}/src/a.ts`, { text: 'secret', stamp: 'x', ends: '\n' });
  expect([...tab.values()].join('')).not.toContain('secret');
});

test('the tabs and the side come back, and an older page’s file gets a tab', () => {
  const left = {
    ...shown(shown(freshPlace(DIR), `${DIR}/a.ts`, { isKept: true }), `${DIR}/b.ts`),
    side: 'search',
  } as const;
  keepPlace('r/1', DIR, left);
  expect(placeFor('r/1', DIR, undefined)).toEqual(left);
  const { tabs, side, ...old } = left;
  tab.set('lol.files', JSON.stringify([[`r/1\n${DIR}`, old]]));
  expect(placeFor('r/1', DIR, undefined)).toMatchObject({
    tabs: [{ path: `${DIR}/b.ts`, isKept: false, isChange: false }],
    side: 'tree',
  });
  // What nobody can read is left out.
  tab.set(
    'lol.files',
    JSON.stringify([[`r/1\n${DIR}`, { ...old, isOpen: false, tabs: [3, {}], side: 'x' }]]),
  );
  expect(placeFor('r/1', DIR, undefined)).toMatchObject({ tabs: [], side: 'tree' });
  // Its changes are asked for: they are what its tab shows.
  const file = placeFor('r/2', DIR, at(`${DIR}/c.ts`, { isChange: true }));
  expect(file.tabs).toEqual([{ path: `${DIR}/c.ts`, isKept: false, isChange: true }]);
});

test('what is asked for is shown over what was left, and the folders stay unfolded', () => {
  const left = unfold(shown(placeFor('r/1', DIR, undefined), `${DIR}/src/a.ts`), [`${DIR}/docs`]);
  keepPlace('r/1', DIR, left);
  const file = placeFor('r/1', DIR, at(`${DIR}/web/app/b.ts`));
  expect(file.seen.map(({ path }) => path)).toEqual([`${DIR}/web/app/b.ts`, `${DIR}/src/a.ts`]);
  expect(file.unfolded.toSorted()).toEqual(
    ['docs', 'src', 'web', 'web/app'].map((name) => `${DIR}/${name}`),
  );
  expect([file.dir, file.isOpen]).toEqual([DIR, true]);
  // A folder is unfolded itself, and no file is over it on a phone.
  const folder = placeFor('r/1', DIR, at(`${DIR}/web`, { kind: 'dir', root: `${DIR}/web` }));
  expect([folder.dir, folder.isOpen, folder.unfolded.includes(`${DIR}/web`)]).toEqual([
    DIR,
    false,
    true,
  ]);
  expect(placeFor('r/1', DIR, at(DIR, { kind: 'dir' })).dir).toBe(DIR);
});

test('a file from elsewhere is seen in its own repository', () => {
  const other = placeFor('r/1', DIR, at('/etc/ssh/sshd_config', { root: '/etc/ssh' }));
  expect([other.dir, other.unfolded]).toEqual(['/etc/ssh', []]);
  const above = placeFor('r/1', `${DIR}/web`, at(`${DIR}/src/lol/a.cpp`));
  expect([above.dir, above.unfolded.length]).toEqual([DIR, 2]);
});

test('the last twenty places and files are kept, and none of a terminal that is gone', () => {
  const place = placeFor('r/0', DIR, undefined);
  for (let n = 0; n <= MOST_PLACES; n += 1) keepPlace(`r/${n}`, DIR, { ...place, scroll: n + 1 });
  expect(placeFor('r/0', DIR, undefined).scroll).toBe(0);
  expect(placeFor('r/1', DIR, undefined).scroll).toBe(2);
  dropPlaces((of) => of !== 'r/7');
  expect(placeFor('r/1', DIR, undefined).scroll).toBe(0);
  expect(placeFor('r/7', DIR, undefined).scroll).toBe(8);
  let many = place;
  for (let n = 0; n < 30; n += 1) many = shown(many, `${DIR}/${n}.ts`);
  many = shown({ ...many, seen: many.seen.map((each) => ({ ...each, top: 9 })) }, `${DIR}/28.ts`);
  expect(many.seen).toHaveLength(MOST_SEEN);
  expect(many.seen[0]).toEqual({ path: `${DIR}/28.ts`, top: 9 });
});

test('what cannot be read is as if nothing was kept, and a browser that keeps nothing is no trouble', () => {
  const place = { ...placeFor('r/1', DIR, undefined), scroll: 5 };
  for (const bad of ['{', '7', '[1,[2],["r/1\\n/w/shop"],["r/1\\n/w/shop",{"dir":3}]]']) {
    tab.set('lol.files', bad);
    expect(placeFor('r/1', DIR, undefined).scroll).toBe(0);
  }
  // Of another page, with fields this one does not know.
  tab.set(
    'lol.files',
    JSON.stringify([[`r/1\n${DIR}`, { dir: DIR, seen: [{ path: 3 }], isOpen: true, scroll: -4 }]]),
  );
  expect(placeFor('r/1', DIR, undefined)).toEqual({ ...place, scroll: 0 });
  const no = (): never => {
    throw new DOMException('denied', 'SecurityError');
  };
  storage({ getItem: no, setItem: no });
  keepPlace('r/1', DIR, place);
  expect(placeFor('r/1', DIR, undefined).scroll).toBe(5);
  dropPlaces(() => true);
  expect(placeFor('r/1', DIR, undefined).scroll).toBe(0);
});

test('the way down to a file, also from the root of the server', () => {
  expect(between('/', '/etc/ssh/a')).toEqual(['/etc/ssh', '/etc']);
  expect(between('/w', '/w/a')).toEqual([]);
  expect([isUnder('/w', '/wide/a'), isUnder('/', '/a'), isUnder('/w', '/w')]).toEqual([
    false,
    true,
    false,
  ]);
});

test('a text goes with its file to another name, and is forgotten with it', () => {
  const text = { text: 'a', stamp: '', ends: null };
  for (const path of ['/m/a/1', '/m/ab', '/m/a']) texts.keep('r/m', path, text);
  texts.move('r/m', '/m/a', '/m/b');
  const known = (...paths: readonly string[]) => paths.map((path) => texts.of('r/m', path)?.text);
  expect(known('/m/a/1', '/m/a', '/m/b/1', '/m/b', '/m/ab')).toEqual([
    ...[undefined, undefined, 'a', 'a', 'a'],
  ]);
  texts.move('r/m', '/m/b', undefined);
  expect(known('/m/b/1', '/m/b', '/m/ab')).toEqual([undefined, undefined, 'a']);
});

test('only the last few texts stay in memory', () => {
  const text = (n: number) => ({ text: `${n}`, stamp: '', ends: null });
  for (let n = 0; n < 9; n += 1) texts.keep('r/b', `/${n}`, text(n));
  expect([texts.of('r/b', '/0'), texts.of('r/b', '/8'), texts.of('r/c', '/8')]).toEqual([
    undefined,
    text(8),
    undefined,
  ]);
});
