import { expect, test } from '@ultimat3/testing';
import { fitted, moved, zoomed } from './place';

const PICTURE = { width: 1000, height: 500 };
const ROOM = { width: 500, height: 500 };

test('at first all of it is in sight, and a small one is not blown up', () => {
  expect(fitted(PICTURE, ROOM)).toEqual({ x: 0, y: 0, scale: 0.5 });
  expect(fitted({ width: 16, height: 16 }, ROOM).scale).toBe(1);
  // Before the window has a size.
  expect(fitted(PICTURE, { width: 0, height: 0 }).scale).toBe(1);
});

test('what is under the mouse stays there while it grows', () => {
  const at = { x: 100, y: -40 };
  const before = { x: 0, y: 0, scale: 1 };
  const after = zoomed(before, 2, PICTURE, ROOM, at);
  const under = ({ x, y, scale }: typeof before) => [(at.x - x) / scale, (at.y - y) / scale];
  expect(after.scale).toBe(2);
  expect(under(after)).toEqual(under(before));
});

test('it grows to an end, and shrinks to what is all in sight, in the middle', () => {
  expect(zoomed({ x: 0, y: 0, scale: 20 }, 5, PICTURE, ROOM).scale).toBe(32);
  expect(zoomed({ x: 90, y: 9, scale: 1 }, 0.1, PICTURE, ROOM)).toEqual({ x: 0, y: 0, scale: 0.5 });
});

test('it cannot be lost out of the window', () => {
  expect(moved({ x: 0, y: 0, scale: 1 }, { x: 9000, y: -9000 }, PICTURE)).toEqual({
    x: 500,
    y: -250,
    scale: 1,
  });
});
