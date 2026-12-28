import { expect, test } from '@ultimat3/testing';
import { El } from '../testing/page';
import { takeHands } from './hands';

/** A surface of 400 × 300, and what the hands on it said. */
const surface = () => {
  const el = new El('div');
  const said: (readonly [string, ...number[]])[] = [];
  const closing = new AbortController();
  const round = (value: number) => Math.round(value * 100) / 100;
  takeHands(
    el as never,
    {
      move: ({ x, y }) => said.push(['move', x, y]),
      zoom: (by, { x, y }) => said.push(['zoom', round(by), x, y]),
      press: ({ x, y }) => said.push(['press', x, y]),
    },
    closing.signal,
  );
  const at = (type: string, clientX: number, clientY: number, pointerId = 1, button = 0) =>
    el.fire(type, { clientX, clientY, pointerId, button });
  return { el, said, at, close: () => closing.abort() };
};

test('a press without a move is a press, from the middle of the surface', () => {
  const { el, said, at } = surface();
  at('pointerdown', 250, 150);
  at('pointermove', 252, 151);
  at('pointerup', 252, 151);
  expect(said).toEqual([['press', 52, 1]]);
  expect(el.captured).toEqual([1]);
  at('pointerdown', 250, 150, 1, 2);
  at('pointerup', 250, 150, 1, 2);
  expect(said).toHaveLength(1);
});

test('what is held is moved, and is no press afterwards', () => {
  const { said, at } = surface();
  at('pointermove', 9, 9);
  at('pointerdown', 100, 100);
  at('pointermove', 120, 90);
  at('pointerup', 120, 90);
  expect(said).toEqual([['move', 20, -10]]);
});

test('two fingers make it larger where they are, and the one that stays does not press', () => {
  const { said, at } = surface();
  at('pointerdown', 150, 150, 1);
  at('pointerdown', 250, 150, 2);
  at('pointermove', 350, 150, 2);
  expect(said).toEqual([
    ['move', 50, 0],
    ['zoom', 2, 50, 0],
  ]);
  at('pointercancel', 350, 150, 2);
  at('pointerup', 150, 150, 1);
  expect(said).toHaveLength(2);
});

test('a wheel zooms and does not scroll the page; with Ctrl it is a touchpad', () => {
  const { el, said, close } = surface();
  const wheel = (fields: object) =>
    el.fire('wheel', { clientX: 200, clientY: 150, deltaMode: 0, ctrlKey: false, ...fields });
  expect(wheel({ deltaY: -100 })).toBe(true);
  wheel({ deltaY: 100 });
  wheel({ deltaY: -3, deltaMode: 1 });
  wheel({ deltaY: -10, ctrlKey: true });
  expect(said.map(([, by]) => by)).toEqual([1.2, 0.84, 1.09, 1.11]);
  close();
  expect(wheel({ deltaY: -100 })).toBe(false);
  expect(said).toHaveLength(4);
});
