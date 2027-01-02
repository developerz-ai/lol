// What the page says a key does, it does: each that is named anywhere is pressed where it is heard.
import { expect, test } from 'bun:test';
import { wayOf } from '../files/diff/step-key';
import { treeKey } from '../files/tree/keys';
import type { Item } from '../files/tree/rows';
import { windowKey } from '../files/window-keys';
import { type KeyPress, shortcutOf } from '../nav/shortcut-of';
import { keyNames } from './key-names';
import { comboOf, comboOfSession, KEYS, type KeyOf, withKey } from './keys-of';

const NAMES: Readonly<Record<string, string>> = {
  ...{ up: 'ArrowUp', left: 'ArrowLeft', plus: '+', minus: '-', enter: 'Enter', escape: 'Escape' },
  ...{ f2: 'F2', f7: 'F7', delete: 'Delete', arrows: 'ArrowDown', '1…9': '3' },
};

/** What a browser tells of it: a letter is a capital while Shift is held. */
const pressed = (combo: string): KeyPress => {
  const keys = combo.split('+');
  const key = keys.at(-1) ?? '';
  const shiftKey = keys.includes('shift');
  const own = NAMES[key] ?? (shiftKey ? key.toUpperCase() : key);
  return {
    key: own,
    code: /^\d$/.test(own) ? `Digit${own}` : `Key${key.toUpperCase()}`,
    altKey: keys.includes('alt'),
    ctrlKey: keys.includes('mod'),
    metaKey: false,
    shiftKey,
  };
};

const ROW = { kind: 'file', path: '/w/a', level: 0 } as Item;
const onPage = (press: KeyPress) => shortcutOf(press, false)?.does;
const inWindow = (press: KeyPress) => windowKey(press);
const onRow = (press: KeyPress) => treeKey([ROW], ROW, press)?.does;

/** Heard by one place alone, which has a test of its own; or by the browser. */
const ELSEWHERE: readonly KeyOf[] = [
  ...(['edit', 'findHere', 'nextMatch', 'previousMatch', 'startAgain'] as const),
  ...(['fileStart', 'fileEnd'] as const),
  'closeWindow',
];

const DOES: Readonly<Record<string, readonly [(press: KeyPress) => unknown, unknown]>> = {
  switch: [onPage, 'switch'],
  sessions: [onPage, 'session'],
  newTask: [onPage, 'new'],
  newTerminal: [onPage, 'terminal'],
  side: [onPage, 'side'],
  home: [onPage, 'home'],
  keys: [(press) => [onPage(press), inWindow(press)], ['keys', 'keys']],
  splitRight: [onPage, 'split'],
  splitDown: [onPage, 'split'],
  movePane: [onPage, 'move'],
  leavePanes: [onPage, 'move'],
  largerPane: [onPage, 'grow'],
  smallerPane: [onPage, 'grow'],
  files: [onPage, 'files'],
  fileFromPane: [onPage, 'file'],
  about: [onPage, 'about'],
  closePane: [onPage, 'close'],
  goToFile: [inWindow, 'file'],
  findInFiles: [inWindow, 'search'],
  tree: [inWindow, 'tree'],
  changes: [inWindow, 'changes'],
  newFile: [inWindow, 'new'],
  fileList: [inWindow, 'side'],
  closeTab: [inWindow, 'close'],
  save: [inWindow, 'save'],
  rename: [onRow, 'rename'],
  delete: [onRow, 'delete'],
  copyPath: [onRow, 'copy'],
  nextChange: [(press) => wayOf(press as KeyboardEvent), 1],
  previousChange: [(press) => wayOf(press as KeyboardEvent), -1],
};

test('each key that is named does what it is named for', () => {
  const all = Object.keys(KEYS) as KeyOf[];
  expect(all.filter((of) => !(of in DOES))).toEqual([...ELSEWHERE].sort(byPlace(all)));
  for (const [of, [hear, does]] of Object.entries(DOES)) {
    for (const combo of KEYS[of as KeyOf]) {
      expect([combo, hear(pressed(combo))]).toEqual([combo, does]);
    }
  }
});

const byPlace = (all: readonly string[]) => (a: string, b: string) =>
  all.indexOf(a) - all.indexOf(b);

test('of two the one that works everywhere is named, and only the first nine have a number', () => {
  expect([comboOf('newTask'), comboOf('files')]).toEqual(['alt+shift+n', 'alt+shift+f']);
  expect([0, 8, 9, -1].map(comboOfSession)).toEqual(['alt+1', 'alt+9', undefined, undefined]);
});

test('a Mac has its own signs, in the order of its menus', () => {
  expect(keyNames('mod+shift+f', true)).toBe('⇧⌘F');
  expect(keyNames('alt+shift+n', true)).toBe('⌥⇧N');
  expect(keyNames('mod+shift+f', false)).toBe('Ctrl Shift F');
});

test('a tooltip ends with the key, and under a finger it does not', () => {
  const own = Object.getOwnPropertyDescriptor(globalThis, 'matchMedia');
  const under = (isTouch: boolean): string => {
    Object.defineProperty(globalThis, 'matchMedia', {
      configurable: true,
      value: () => ({ matches: isTouch }),
    });
    return withKey('Rename', 'rename');
  };
  expect([under(false), under(true), withKey('Close', undefined)]).toEqual([
    ...['Rename (F2)', 'Rename', 'Close'],
  ]);
  if (own === undefined) Reflect.deleteProperty(globalThis, 'matchMedia');
  else Object.defineProperty(globalThis, 'matchMedia', own);
});
