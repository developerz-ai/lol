import { afterEach, expect, mock, test } from 'bun:test';
import type { FileList } from '@web/protocol';
import type { Repos, Said } from '../../git/repos';
import type { Deck } from '../../store/types';

// The browser's Solid: under `bun test` its name answers the server's, where nothing reacts.
mock.module('solid-js', () => require('../../../../../../node_modules/solid-js/dist/solid.js'));
const { createMemo, createRoot, createSignal, flush } = await import('solid-js');
const { createFolders } = await import('./folders');
const { keepFresh, stirredBy } = await import('./fresh');
const { createReposHere } = await import('../repos-here');
const { relayError } = await import('../../store/error');

const own = Object.getOwnPropertyDescriptor(globalThis, 'document');
afterEach(() => {
  if (own === undefined) Reflect.deleteProperty(globalThis, 'document');
  else Object.defineProperty(globalThis, 'document', own);
});

/** Each test has a server of its own: what was read stays in memory. */
let count = 0;
const serverOf = (files: Record<string, readonly string[]>) => {
  count += 1;
  const asked: string[] = [];
  const late: (() => void)[] = [];
  let isLate = false;
  const call = async (_: string, verb: string, { dir }: { dir: string }): Promise<FileList> => {
    expect(verb).toBe('files.list');
    asked.push(dir);
    const names = files[dir];
    if (isLate) await new Promise<void>((go) => late.push(go));
    if (names === undefined) throw relayError({ code: 'not_found', message: 'gone' });
    if (names[0] === 'away') throw relayError({ code: 'offline', message: 'away' });
    const entries = names.map((name) => ({ name, kind: 'file', size: 1 }) as const);
    return { dir, entries, more: false };
  };
  return {
    box: `folders/${count}`,
    deck: { call } as unknown as Pick<Deck, 'call'>,
    asked,
    late,
    delay: (is: boolean) => {
      isLate = is;
    },
  };
};
const settled = async (): Promise<void> => {
  for (let turn = 0; turn < 5; turn += 1) {
    await Bun.sleep(0);
    flush();
  }
};
const namesIn = (list: FileList | undefined) => list?.entries.map(({ name }) => name);

test('a folder is read once when it is opened, four at a time, and again when it is asked for', async () => {
  const dirs = ['/1', '/2', '/3', '/4', '/5', '/6'];
  const server = serverOf(Object.fromEntries(dirs.map((dir) => [dir, ['a']])));
  const repos: string[] = [];
  const folders = createRoot(() =>
    createFolders(server.deck, server.box, (dir) => repos.push(dir)),
  );
  server.delay(true);
  void folders.open(dirs);
  void folders.open(dirs);
  void folders.again(['/1']);
  await settled();
  expect(server.asked).toEqual(['/1', '/2', '/3', '/4']);
  // One that waits is not asked for twice; one that runs may be too early to know.
  void folders.again(['/5', '/1']);
  server.delay(false);
  for (const go of server.late.splice(0)) go();
  await settled();
  expect(server.asked.toSorted()).toEqual(['/1', '/1', '/2', '/3', '/4', '/5', '/6']);
  expect(namesIn(folders.of('/6').list)).toEqual(['a']);
  await folders.again(['/6']);
  expect(server.asked.at(-1)).toBe('/6');
  expect(repos).toEqual([]);
});

test('an answer that comes after a newer one is dropped, and one that says the same draws nothing', async () => {
  const files: Record<string, readonly string[]> = { '/a': ['old'] };
  const server = serverOf(files);
  let drawn = 0;
  const { folders } = createRoot(() => {
    const folders = createFolders(server.deck, server.box, () => {});
    const seen = createMemo(() => {
      drawn += 1;
      return folders.of('/a').list;
    });
    return { folders, seen };
  });
  server.delay(true);
  void folders.again(['/a']);
  await settled();
  files['/a'] = ['new'];
  void folders.again(['/a']);
  await settled();
  server.late[1]?.();
  await settled();
  server.late[0]?.();
  await settled();
  expect(namesIn(folders.of('/a').list)).toEqual(['new']);
  server.delay(false);
  const before = drawn;
  await folders.again(['/a']);
  await settled();
  expect(drawn).toBe(before);
});

test('what a folder was said to hold before it was moved does not come back for its old name', async () => {
  const files: Record<string, readonly string[]> = { '/w/src': ['a'], '/w/src/in': ['b'] };
  const server = serverOf(files);
  const folders = createRoot(() => createFolders(server.deck, server.box, () => {}));
  await folders.open(['/w/src']);
  server.delay(true);
  void folders.again(['/w/src', '/w/src/in']);
  await settled();
  folders.move('/w/src', '/w/lib');
  await settled();
  for (const go of server.late.splice(0)) go();
  await settled();
  expect([folders.of('/w/src'), folders.of('/w/src/in')]).toEqual([{}, {}]);
  expect(namesIn(folders.of('/w/lib').list)).toEqual(['a']);
  // Nor for one that is gone; one that takes its name is read.
  void folders.again(['/w/lib']);
  await settled();
  folders.move('/w/lib', undefined);
  for (const go of server.late.splice(0)) go();
  await settled();
  expect(folders.of('/w/lib')).toEqual({});
  files['/w/lib'] = ['new'];
  server.delay(false);
  await folders.open(['/w/lib']);
  await settled();
  expect(namesIn(folders.of('/w/lib').list)).toEqual(['new']);
});

test('one that cannot be read keeps what it had; one that is gone does not, and the one above is read', async () => {
  const files: Record<string, readonly string[]> = { '/w': ['a'], '/w/a': ['b', '.git'] };
  const server = serverOf(files);
  const repos: string[] = [];
  const make = () =>
    createRoot(() => createFolders(server.deck, server.box, (dir) => repos.push(dir)));
  const folders = make();
  void folders.open(['/w', '/w/a']);
  await settled();
  expect(repos).toEqual(['/w/a']);
  files['/w/a'] = ['away'];
  await folders.again(['/w/a']);
  await settled();
  expect(folders.of('/w/a')).toMatchObject({ why: { code: 'offline' } });
  expect(namesIn(folders.of('/w/a').list)).toEqual(['b', '.git']);
  // A window that is opened anew has it at once.
  expect(namesIn(make().of('/w/a').list)).toEqual(['b', '.git']);
  delete files['/w/a'];
  server.asked.length = 0;
  await folders.again(['/w/a']);
  await settled();
  expect(folders.of('/w/a')).toEqual({ why: { code: 'not_found', message: 'gone' } });
  expect(server.asked).toEqual(['/w/a', '/w']);
  // Should it come back it is read, and only then.
  files['/w/a'] = ['b'];
  void folders.open(['/w/a']);
  await settled();
  expect(server.asked).toHaveLength(2);
  folders.forget('/w/a');
  void folders.open(['/w/a']);
  await settled();
  expect(namesIn(folders.of('/w/a').list)).toEqual(['b']);
});

test('a folder that is called otherwise has what it had, and is read under its new name', async () => {
  const server = serverOf({ '/a': ['x'], '/a/b': ['y'], '/ab': ['z'], '/c': ['x'] });
  const folders = createRoot(() => createFolders(server.deck, server.box, () => {}));
  void folders.open(['/a', '/a/b', '/ab']);
  await settled();
  folders.move('/a', '/c');
  flush();
  const names = (dir: string) => namesIn(folders.of(dir).list);
  expect([names('/c'), names('/c/b'), names('/a'), names('/ab')]).toEqual([
    ['x'],
    ['y'],
    undefined,
    ['z'],
  ]);
  void folders.open(['/c', '/ab']);
  await settled();
  expect(server.asked.slice(3)).toEqual(['/c']);
  folders.move('/c', undefined);
  flush();
  expect(names('/c/b')).toBeUndefined();
});

/** What git says, in the hand of a test. */
const reposOf = () => {
  const said = new Map<string, ReturnType<typeof createSignal<Said | undefined>>>();
  const of = (dir: string) => {
    const known = said.get(dir) ?? createSignal<Said | undefined>();
    said.set(dir, known);
    return known;
  };
  const held: string[] = [];
  const repos: Repos = {
    said: (_, dir) => of(dir)[0](),
    hold: (_, dir) => {
      held.push(dir);
      return () => held.splice(held.indexOf(dir), 1);
    },
    touched: () => {},
  };
  return { repos, held, say: (dir: string, next: Said) => of(dir)[1](next) };
};
const file = (path: string, state: 'new' | 'changed' | 'gone' = 'changed') => ({
  ...{ path, name: path.slice(1), state },
});
const repo = (root: string, commit = '1') => ({
  ...{ root, branch: 'main', commit, upstream: null, ahead: 0, behind: 0 },
});

test('each repository in the tree is held as long as it is in view, and told once', async () => {
  const { repos, held, say } = reposOf();
  const [dir, setDir] = createSignal('/w/a', { ownedWrite: true });
  const { here, dispose } = createRoot((dispose) => ({
    here: createReposHere(repos, 'r/x', dir),
    dispose,
  }));
  flush();
  here.found('/w/a/in');
  here.found('/w/a/in');
  flush();
  expect(held).toEqual(['/w/a', '/w/a/in']);
  expect([here.told(), here.around('/w/a/x')]).toEqual([[], undefined]);
  say('/w/a', { files: [file('/w/a/1')], more: false, repo: repo('/w') });
  say('/w/a/in', { files: [file('/w/a/in/2', 'new')], more: false, repo: repo('/w/a/in') });
  flush();
  expect(here.repos().map(({ root }) => root)).toEqual(['/w', '/w/a/in']);
  expect([here.around('/w/z')?.root, here.around('/w/a/in/b')?.root]).toEqual(['/w', '/w/a/in']);
  expect(here.marks().get('/w/a')?.inside).toBe(2);
  setDir('/w');
  flush();
  expect(held).toEqual(['/w/a/in', '/w']);
  // The same one, asked for by another folder of it.
  here.found('/w/b');
  say('/w', { files: [], more: false, repo: repo('/w') });
  say('/w/b', { files: [], more: false, repo: repo('/w') });
  flush();
  expect(here.repos().map(({ dir: from }) => from)).toEqual(['/w', '/w/a/in']);
  dispose();
  expect(held).toEqual([]);
});

test('another commit moves all of its folders, a file that was written again none', () => {
  const told = (said: Omit<Said, 'more'>) => ({
    ...{ dir: '/w', root: '/w', said: { more: false, ...said } },
  });
  const was = told({ files: [file('/w/a/1')], repo: repo('/w') });
  const isStirred = stirredBy(was, told({ files: [file('/w/a/1')], repo: repo('/w', '2') }));
  expect([isStirred?.('/w/b'), isStirred?.('/x')]).toEqual([true, false]);
  const again = told({ files: [{ ...file('/w/a/1'), at: 7 }], repo: repo('/w') });
  expect(stirredBy(was, again)).toBeUndefined();
  expect(stirredBy(was, told({ files: [], repo: repo('/w') }))?.('/w/a')).toBe(true);
});

test('the open folders are read again where names moved, and when somebody comes back to the window', async () => {
  const { repos, say } = reposOf();
  const server = serverOf({ '/w': ['a', 'b'], '/w/a': ['1'], '/w/b': ['2'] });
  const listeners = new Map<string, () => void>();
  const page = {
    visibilityState: 'visible',
    addEventListener: (name: string, run: () => void) => listeners.set(name, run),
    removeEventListener: (name: string) => listeners.delete(name),
  };
  Object.defineProperty(globalThis, 'document', { configurable: true, value: page });
  Object.defineProperty(globalThis, 'window', { configurable: true, value: page });
  let now = 0;
  let stirs = 0;
  const dispose = createRoot((end) => {
    const here = createReposHere(repos, server.box, () => '/w');
    const folders = createFolders(server.deck, server.box, here.found);
    void folders.open(['/w', '/w/a', '/w/b']);
    keepFresh({
      ...{ told: here.told, marks: here.marks, folders },
      dirs: () => ['/w', '/w/a', '/w/b'],
      onStir: () => {
        stirs += 1;
      },
      now: () => now,
    });
    return end;
  });
  await settled();
  const asked = async (): Promise<readonly string[]> => {
    await settled();
    return server.asked.splice(0).toSorted();
  };
  await asked();
  // The first word of git agrees with what was read: nothing to do.
  say('/w', { files: [file('/w/a/1')], more: false, repo: repo('/w') });
  expect(await asked()).toEqual([]);
  say('/w', { files: [{ ...file('/w/a/1'), at: 3 }], more: false, repo: repo('/w') });
  expect(await asked()).toEqual([]);
  // One came: the list does not have it, and git says so for as long as it is there.
  const files = [file('/w/a/1'), file('/w/b/new', 'new')];
  say('/w', { files, more: false, repo: repo('/w') });
  expect([await asked(), stirs]).toEqual([['/w', '/w/b'], 1]);
  say('/w', { files: [...files, { ...file('/w/a/1'), at: 9 }], more: false, repo: repo('/w') });
  expect(await asked()).toEqual([]);
  say('/w', { files: [], more: false, repo: repo('/w', '2') });
  expect(await asked()).toEqual(['/w', '/w/a', '/w/b']);
  // Looked at again; the browser tells it twice, and a hidden page is not looked at.
  now = 5000;
  page.visibilityState = 'hidden';
  listeners.get('visibilitychange')?.();
  expect(await asked()).toEqual([]);
  page.visibilityState = 'visible';
  listeners.get('visibilitychange')?.();
  listeners.get('focus')?.();
  expect(await asked()).toEqual(['/w', '/w/a', '/w/b']);
  dispose();
  expect([...listeners.keys()]).toEqual([]);
  Reflect.deleteProperty(globalThis, 'window');
});
