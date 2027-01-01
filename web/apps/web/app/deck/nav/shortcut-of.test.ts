import { describe, expect, test } from 'bun:test';
import { type KeyPress, shortcutOf } from './shortcut-of';

const press = (key: string, more: Partial<KeyPress> = {}): KeyPress => ({
  key,
  code: '',
  altKey: false,
  ctrlKey: false,
  metaKey: false,
  shiftKey: false,
  ...more,
});

test('letters stay letters where somebody types, and with a key held that means something else', () => {
  for (const key of ['n', 't', 'h', '?']) {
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
  expect(shortcutOf(press('t'), false)).toEqual({ does: 'terminal' });
});

describe('with Alt and Shift', () => {
  const held = { altKey: true, shiftKey: true };

  test('everything else is the program’s in the terminal', () => {
    for (const key of ['a', '.', '<', 'Enter', 'constructor']) {
      expect(shortcutOf(press(key, held), true)).toBeUndefined();
    }
    expect(shortcutOf(press('r', { altKey: true }), true)).toBeUndefined();
    expect(shortcutOf(press('R', { shiftKey: true }), true)).toBeUndefined();
    expect(shortcutOf(press('ArrowLeft', { altKey: true }), true)).toBeUndefined();
    expect(shortcutOf(press('R', { ...held, ctrlKey: true }), true)).toBeUndefined();
  });

  test('the same keys do the same on every keyboard', () => {
    expect(shortcutOf(press('R', held), true)).toEqual({ does: 'split', way: 'row' });
    expect(shortcutOf(press('D', held), true)).toEqual({ does: 'split', way: 'column' });
    expect(shortcutOf(press('ArrowUp', held), true)).toEqual({ does: 'move', to: 'up' });
    expect(shortcutOf(press('+', held), true)).toEqual({ does: 'grow', by: 1 });
    expect(shortcutOf(press('F', held), true)).toEqual({ does: 'files' });
    expect(shortcutOf(press('Ø', { ...held, code: 'KeyO' }), true)).toEqual({ does: 'file' });
    expect(shortcutOf(press('G', held), true)).toEqual({ does: 'about' });
    expect(shortcutOf(press('_', held), true)).toEqual({ does: 'grow', by: -1 });
    // A Mac types another letter then, and it goes by the place of the key.
    expect(shortcutOf(press('ˇ', { ...held, code: 'KeyT' }), true)).toEqual({ does: 'terminal' });
    expect(shortcutOf(press('±', { ...held, code: 'Equal' }), true)).toEqual({
      does: 'grow',
      by: 1,
    });
    // Another layout has the letter elsewhere: what is printed on the key counts.
    expect(shortcutOf(press('X', { ...held, code: 'KeyB' }), true)).toEqual({ does: 'close' });
  });
});
