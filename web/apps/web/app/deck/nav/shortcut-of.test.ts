import { expect, test } from 'bun:test';
import { type KeyPress, shortcutOf } from './shortcut-of';

const press = (key: string, more: Partial<KeyPress> = {}): KeyPress => ({
  key,
  code: '',
  altKey: false,
  ctrlKey: false,
  metaKey: false,
  ...more,
});

test('letters stay letters where somebody types, and with a key held that means something else', () => {
  for (const key of ['n', 'h', '?']) {
    expect(shortcutOf(press(key), true)).toBeUndefined();
    expect(shortcutOf(press(key, { ctrlKey: true }), false)).toBeUndefined();
    expect(shortcutOf(press(key, { altKey: true }), false)).toBeUndefined();
  }
  expect(shortcutOf(press('x'), false)).toBeUndefined();
  expect(shortcutOf(press('k', { ctrlKey: true, altKey: true }), false)).toBeUndefined();
  expect(shortcutOf(press('0', { altKey: true, code: 'Digit0' }), false)).toBeUndefined();
});

test('the switcher and the sessions by number work everywhere, in a terminal too', () => {
  expect(shortcutOf(press('k', { metaKey: true }), true)).toEqual({ does: 'switch' });
  expect(shortcutOf(press('K', { ctrlKey: true }), true)).toEqual({ does: 'switch' });
  // What a Mac types with alt and 3.
  expect(shortcutOf(press('£', { altKey: true, code: 'Digit3' }), true)).toEqual({
    does: 'session',
    at: 2,
  });
});

test('where nobody types a letter is enough', () => {
  expect(shortcutOf(press('?'), false)).toEqual({ does: 'keys' });
  expect(shortcutOf(press('n'), false)).toEqual({ does: 'new' });
  expect(shortcutOf(press('h'), false)).toEqual({ does: 'home' });
});
