import { afterAll, afterEach, expect, mock, test } from 'bun:test';
import type { FilesSheet } from './window-state';

// The browser's Solid: under `bun test` its name answers the server's, where nothing reacts.
mock.module('solid-js', () => require('../../../../../node_modules/solid-js/dist/solid.js'));
const { createRoot, flush } = await import('solid-js');
const { createFilesState } = await import('./window-state');
const { placeFor } = await import('./places');
const { keepDraft } = await import('./drafts');

const own = Object.getOwnPropertyDescriptor(globalThis, 'sessionStorage');
const tab = new Map<string, string>();
Object.defineProperty(globalThis, 'sessionStorage', {
  configurable: true,
  value: {
    getItem: (key: string) => tab.get(key) ?? null,
    setItem: (key: string, value: string) => void tab.set(key, value),
  },
});
afterEach(() => tab.clear());
afterAll(() => {
  if (own === undefined) Reflect.deleteProperty(globalThis, 'sessionStorage');
  else Object.defineProperty(globalThis, 'sessionStorage', own);
});

const open = (more: Partial<FilesSheet> = {}) => {
  let due: (() => void) | undefined;
  const made = createRoot((dispose) => ({
    dispose,
    state: createFilesState({ name: 'files', box: 'r/b', of: 'r/1', dir: '/w', ...more }, (run) => {
      due = run;
      return () => {
        due = undefined;
      };
    }),
  }));
  return { ...made, rest: () => due?.() };
};
const at = (path: string, more: object = {}) =>
  ({ path, kind: 'file', root: '/w', line: undefined, ...more }) as const;
const kept = () => placeFor('r/1', '/w', undefined);

test('what is asked for says where it begins: at a line, at the changes, at a name, or as it was left', () => {
  const byLine = open({ at: at('/w/a', { line: 3 }) });
  expect([byLine.state.toOf('/w/a'), byLine.state.place().side]).toEqual([
    { path: '/w/a', line: 3 },
    'tree',
  ]);
  expect([byLine.state.isFileFirst, byLine.state.toOf('/w/b')]).toEqual([true, undefined]);
  byLine.state.beside('search');
  byLine.dispose();
  // As it was left: in the field of the search, and not in the file.
  const again = open();
  expect([again.state.place().side, again.state.open(), again.state.isFileFirst]).toEqual([
    'search',
    '/w/a',
    false,
  ]);
  again.dispose();
  const byName = open({ find: true });
  expect([byName.state.place().side, byName.state.isFileFirst]).toEqual(['tree', false]);
  byName.dispose();
  const changes = open({ at: at('/w/c', { isChange: true }) });
  expect([changes.state.place().side, changes.state.front()?.isChange]).toEqual(['changes', true]);
  changes.dispose();
  expect(open({ side: 'changes' }).state.place().side).toBe('changes');
});

test('another view of the same file is drawn from the start, a look at it again is not', () => {
  const { state } = open();
  state.show('/w/a');
  flush();
  const text = state.front();
  state.show('/w/a', { isKept: true, isChange: false, keys: 'file' });
  flush();
  expect([state.front(), state.toOf('/w/a')]).toEqual([text, { path: '/w/a', line: undefined }]);
  state.show('/w/a', { isChange: true });
  flush();
  const changes = state.front();
  expect([changes?.isChange, state.toOf('/w/a')]).toEqual([true, undefined]);
  // Its text may be shown by now: whoever asks for the changes gets them.
  state.show('/w/a', { isChange: true });
  flush();
  expect(state.front()).not.toBe(changes);
  state.show('/w/b', { line: 4, keys: 'quiet' });
  flush();
  expect(state.toOf('/w/b')).toEqual({ path: '/w/b', line: 4, isQuiet: true });
});

test('a file with something not saved in it makes no room for the next one', () => {
  keepDraft('r/b', '/w/a', { text: 'mine', stamp: '1', ends: '\n' });
  const { state, dispose } = open();
  state.show('/w/a');
  state.show('/w/b');
  state.show('/w/c');
  flush();
  const tabs = () => kept().tabs.map(({ path, isKept }) => [path, isKept]);
  expect(tabs()).toEqual([
    ['/w/a', true],
    ['/w/c', false],
  ]);
  dispose();
  // By a path in a terminal as well.
  tab.clear();
  open({ at: at('/w/a', { line: 3 }) }).dispose();
  expect(tabs()).toEqual([['/w/a', true]]);
  keepDraft('r/b', '/w/a', undefined);
});

test('how far one had scrolled is kept when it comes to rest, and goes with its own file', () => {
  const { state, rest, dispose } = open();
  state.show('/w/a');
  flush();
  state.scrolls('tree', 40);
  state.scrolls('file', 7);
  expect(kept().scroll).toBe(0);
  rest();
  expect([kept().scroll, kept().seen[0]?.top]).toEqual([40, 7]);
  flush();
  state.scrolls('file', 9);
  state.show('/w/b');
  flush();
  expect(kept().seen).toEqual([
    { path: '/w/b', top: 0 },
    { path: '/w/a', top: 9 },
  ]);
  state.scrolls('file', 5);
  dispose();
  expect(kept().seen[0]).toEqual({ path: '/w/b', top: 5 });
});

test('a folder further up on top keeps the way down to where one was unfolded', () => {
  const { state } = open({ dir: '/w' });
  state.unfold(['/w/a']);
  state.lead('/');
  flush();
  expect([state.dir(), [...state.unfolded()]]).toEqual(['/', ['/w/a', '/w']]);
  state.fold(['/w/a']);
  state.typed('x');
  state.keep('/none');
  flush();
  expect([[...state.unfolded()], state.place().typed]).toEqual([['/w'], 'x']);
});

test('closed, back and gone: what is in front follows', () => {
  const { state } = open();
  state.show('/w/a', { isKept: true });
  state.show('/w/b', { isKept: true });
  state.keep('/w/b');
  state.close('/w/b');
  flush();
  expect(state.open()).toBe('/w/a');
  state.moved('/w/a', '/w/c');
  flush();
  expect(state.front()?.path).toBe('/w/c');
  state.back();
  flush();
  expect([state.front(), state.place().tabs.length]).toEqual([undefined, 1]);
  state.show('/w/c');
  state.gone('/w/c');
  flush();
  expect([state.open(), state.place().tabs]).toEqual([undefined, []]);
});
