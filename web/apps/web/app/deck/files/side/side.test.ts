import { expect, test } from 'bun:test';
import type { ChangedFile } from '@web/protocol';
import { labelsOf } from '../labels';
import type { Told } from '../repos-here';
import { crumbsOf } from '../tree/crumbs-of';
import { goesWith } from '../tree/goes-with';
import { markedText, windowKey } from '../window-keys';
import { beside } from './beside';
import { createFilesSide, LEAST, MOST, USUAL } from './kept';

const store = (begin?: string) => {
  const kept = new Map(begin === undefined ? [] : [['lol.files.side', begin]]);
  const own = {
    getItem: (key: string) => kept.get(key) ?? null,
    setItem: (key: string, value: string) => void kept.set(key, value),
  };
  return { own, read: () => JSON.parse(kept.get('lol.files.side') ?? '{}') as unknown };
};

test('the side is as wide as somebody left it, and never out of reach', () => {
  const { own, read } = store();
  const side = createFilesSide(() => own);
  expect([side.width(), side.isHidden()]).toEqual([USUAL, false]);
  // While the hand moves nothing is written.
  side.widen(20, false);
  expect(read()).toEqual({});
  side.widen(21, true);
  side.toggle();
  expect(read()).toEqual({ width: 21, isHidden: true });
  side.toggle();
  side.hide(true);
  expect(createFilesSide(() => own).isHidden()).toBe(true);
  for (const [kept, width] of [
    ['{"width":900}', MOST],
    ['{"width":1}', LEAST],
    ['{"width":"x"}', USUAL],
    ['{', USUAL],
  ] as const) {
    expect(createFilesSide(() => store(kept).own).width()).toBe(width);
  }
  const no = (): never => {
    throw new DOMException('denied', 'SecurityError');
  };
  const none = createFilesSide(() => ({ getItem: no, setItem: no }));
  none.hide(true);
  expect(none.width()).toBe(USUAL);
});

const file = (path: string, more: Partial<ChangedFile> = {}): ChangedFile => ({
  ...{ path, name: path.slice(3), state: 'changed' },
  ...more,
});
const told = (root: string, files: readonly ChangedFile[]): Told => ({
  ...{ dir: root, root, said: { files, more: false } },
});

test('the next file is the one below, over the repositories, and there is none past the last', () => {
  const repos = [
    told('/a', [file('/a/z'), file('/a/b'), file('/a/x', { isConflict: true })]),
    told('/b', [file('/b/c')]),
  ];
  const next = (path: string, way: 1 | -1) => beside(repos, path, way)?.path;
  expect([next('/a/x', 1), next('/a/b', 1), next('/a/z', 1), next('/b/c', 1)]).toEqual([
    '/a/b',
    '/a/z',
    '/b/c',
    undefined,
  ]);
  expect([next('/b/c', -1), next('/a/x', -1)]).toEqual(['/a/z', undefined]);
  // From a file that is not among them to the first, or the last.
  expect([next('/a/other', 1), next('/a/other', -1), beside([], '/a', 1)]).toEqual([
    '/a/x',
    '/b/c',
    undefined,
  ]);
});

test('the way down begins with the repository, and outside of one with the last few folders', () => {
  const names = (dir: string, root?: string) => crumbsOf(dir, root).map(({ name }) => name);
  expect(names('/home/me/shop/web/app', '/home/me/shop')).toEqual(['shop', 'web', 'app']);
  expect(crumbsOf('/home/me/shop', '/home/me/shop')).toEqual([
    { name: 'shop', dir: '/home/me/shop' },
  ]);
  expect(names('/home/me/shop/web')).toEqual(['me', 'shop', 'web']);
  expect(names('/etc', '/home/me/shop')).toEqual(['/', 'etc']);
  expect(names('/')).toEqual(['/']);
});

test('two open files with one name are told apart by their folder', () => {
  const tabs = ['/w/a/index.ts', '/w/b/index.ts', '/w/c.ts'].map((path) => ({
    ...{ path, isKept: true, isChange: false },
  }));
  expect([...labelsOf(tabs).values()]).toEqual([
    { name: 'index.ts', folder: 'a' },
    { name: 'index.ts', folder: 'b' },
    { name: 'c.ts', folder: undefined },
  ]);
});

test('before something goes it is said how much, and whether the last commit has it', () => {
  const changed = new Map([
    ['/w/new', { state: 'new' }],
    ['/w/a/new', { state: 'new' }],
    ['/w/was', { state: 'changed' }],
    ['/w/fresh/1', { state: 'new' }],
    ['/w/c/1', { state: 'changed' }],
    // Taken out of git, and still there: the last commit has another one of that name.
    ['/w/out', { state: 'gone' }],
  ] as const);
  const names = [
    ...['/w/new', '/w/a/new', '/w/a/1', '/w/b/1', '/w/b/2', '/w/was', '/w/fresh/1'],
    ...['/w/c/1', '/w/c/2'],
  ];
  const of = (path: string, kind: 'dir' | 'file', more: object = {}) =>
    goesWith({ path, kind, isRepo: true, isCut: false, changed, names, ...more });
  expect(of('/w/new', 'file').backed).toBe('none');
  // What was changed in it since is in no commit.
  expect(of('/w/was', 'file').backed).toBe('some');
  expect(of('/w/out', 'file').backed).toBe('some');
  expect(of('/w/b/1', 'file').backed).toBe('all');
  // Git was told to look away from it, so it is in no commit either.
  expect(of('/w/.env', 'file').backed).toBe('none');
  // What git ignores in it is in no list, so of a folder nobody can say that all of it comes back.
  expect(of('/w/b', 'dir')).toEqual({ count: 2, backed: 'some' });
  expect(of('/w/a', 'dir')).toEqual({ count: 2, backed: 'some' });
  expect(of('/w/fresh', 'dir')).toEqual({ count: 1, backed: 'none' });
  expect(of('/w/node_modules', 'dir')).toEqual({ count: 0, backed: 'none' });
  expect(of('/w/b', 'dir', { isRepo: false }).backed).toBe('none');
  // The names are on their way: what is changed is known, the rest is not.
  expect(of('/w/was', 'file', { names: undefined }).backed).toBe('some');
  expect(of('/w/b', 'dir', { names: undefined })).toEqual({ count: undefined, backed: undefined });
  expect(of('/w/c', 'dir', { names: undefined }).backed).toBe('some');
  // Git's list was too long, or is an old one: what is not in it may be new all the same.
  const cut = (path: string, kind: 'dir' | 'file') => of(path, kind, { isCut: true }).backed;
  expect([cut('/w/b/1', 'file'), cut('/w/b', 'dir'), cut('/w/a', 'dir')]).toEqual([
    undefined,
    undefined,
    undefined,
  ]);
  expect([cut('/w/was', 'file'), cut('/w/c', 'dir')]).toEqual(['some', 'some']);
  expect([cut('/w/new', 'file'), cut('/w/fresh', 'dir'), cut('/w/.env', 'file')]).toEqual([
    'none',
    'none',
    'none',
  ]);
});

test('the keys of the window are those of every editor, and no letter that is typed', () => {
  const key = (code: string, more: object = {}) =>
    windowKey({
      ...{ key: code.replace('Key', '').toLowerCase(), code },
      ...{ altKey: false, ctrlKey: false, metaKey: false, shiftKey: false },
      ...more,
    });
  expect([key('KeyP', { ctrlKey: true }), key('KeyB', { metaKey: true })]).toEqual([
    'file',
    'side',
  ]);
  expect(key('KeyF', { ctrlKey: true, shiftKey: true })).toBe('search');
  // A Mac types a sign of its own with it: in a field that is what somebody wants.
  const typing = (more: object) =>
    windowKey(
      {
        ...{ key: 'w', code: 'KeyW', altKey: true, ctrlKey: false, metaKey: false },
        ...{ shiftKey: false, ...more },
      },
      true,
    );
  expect(key('KeyW', { altKey: true, key: '∑' })).toBe('close');
  expect([typing({ key: '∑' }), typing({})]).toEqual([undefined, 'close']);
  for (const none of [
    key('KeyP'),
    key('KeyF', { ctrlKey: true }),
    key('KeyP', { ctrlKey: true, shiftKey: true }),
    key('KeyW', { altKey: true, shiftKey: true }),
    key('KeyW', { altKey: true, ctrlKey: true }),
    key('KeyC', { ctrlKey: true }),
  ]) {
    expect(none).toBeUndefined();
  }
});

test('what is marked is looked for: on the page or in the field somebody writes in, one line of it', () => {
  const page = (marked: string, field?: object) =>
    ({ activeElement: field ?? null, getSelection: () => marked }) as unknown as Document;
  expect(markedText(page(' total \nof it'))).toBe('total');
  expect(markedText(page('  '))).toBeUndefined();
  const field = { nodeName: 'TEXTAREA', value: 'const total = 1;', selectionStart: 6 };
  expect(markedText(page('other', { ...field, selectionEnd: 11 }))).toBe('total');
  expect(markedText(page('other', { ...field, selectionEnd: 6 }))).toBeUndefined();
  expect(markedText(page('x'.repeat(500)))).toHaveLength(200);
});
