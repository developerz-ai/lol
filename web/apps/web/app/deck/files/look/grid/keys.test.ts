import { expect, test } from '@ultimat3/testing';
import { isCopy, stepOf } from './keys';

const pressed = (key: string, more: Partial<Parameters<typeof isCopy>[0]> = {}) => ({
  key,
  code: '',
  ctrlKey: false,
  metaKey: false,
  altKey: false,
  shiftKey: false,
  ...more,
});
const inSight = { corner: { row: 40, column: 2 }, page: 10 };

test('a key leads to a cell; the first arrow to one that is in sight', () => {
  const to = (
    key: string,
    more = {},
    chosen: { row: number; column: number } | undefined = undefined,
  ) => stepOf(pressed(key, more), chosen, inSight);
  const at = { row: 5, column: 5 };
  expect(to('ArrowDown')).toEqual({ row: 40, column: 2 });
  for (const [key, row, column] of [
    ['ArrowDown', 6, 5],
    ['ArrowUp', 4, 5],
    ['ArrowLeft', 5, 4],
    ['ArrowRight', 5, 6],
    ['PageDown', 15, 5],
    ['PageUp', -5, 5],
    ['Home', 5, 0],
    ['End', 5, Infinity],
  ] as const) {
    expect(to(key, {}, at)).toEqual({ row, column });
  }
  expect(to('Home', { ctrlKey: true }, at)).toEqual({ row: 0, column: 0 });
  expect(to('End', { ctrlKey: true }, at)).toEqual({ row: Infinity, column: Infinity });
  // These are the browser's, or somebody else's.
  for (const [key, more] of [
    ['a', {}],
    ['Tab', {}],
    ['ArrowDown', { altKey: true }],
    ['ArrowLeft', { metaKey: true }],
    ['ArrowDown', { ctrlKey: true }],
  ] as const) {
    expect(to(key, more, at)).toBeUndefined();
  }
});

test('a copy is asked for with Ctrl or Cmd and C, on every keyboard', () => {
  expect(isCopy(pressed('c', { ctrlKey: true }))).toBe(true);
  expect(isCopy(pressed('C', { metaKey: true }))).toBe(true);
  expect(isCopy(pressed('с', { ctrlKey: true, code: 'KeyC' }))).toBe(true);
  expect(isCopy(pressed('j', { ctrlKey: true, code: 'KeyC' }))).toBe(false);
  expect(isCopy(pressed('c'))).toBe(false);
  expect(isCopy(pressed('C', { ctrlKey: true, shiftKey: true }))).toBe(false);
  expect(isCopy(pressed('c', { ctrlKey: true, altKey: true }))).toBe(false);
});
