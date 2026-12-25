import { expect, test } from 'bun:test';
import { covered, onCovered } from './keyboard';

const view = (height: number) => {
  const listeners = new Set<() => void>();
  const state = {
    offsetTop: 0,
    height,
    scale: 1,
    addEventListener: (_type: string, fn: () => void) => void listeners.add(fn),
    removeEventListener: (_type: string, fn: () => void) => void listeners.delete(fn),
  };
  return {
    state,
    asView: state as unknown as VisualViewport,
    listeners,
    turn: () => {
      for (const fn of listeners) fn();
    },
  };
};
const el = { getBoundingClientRect: () => ({ bottom: 800 }) } as HTMLElement;

test('a browser without a visual viewport covers nothing it could tell', () => {
  const told: number[] = [];
  onCovered(el, null, (pixels) => void told.push(pixels))();
  expect(told).toEqual([]);
});

test('the keyboard opens and closes', () => {
  const told: number[] = [];
  const it = view(800);
  const stop = onCovered(el, it.asView, (pixels) => void told.push(pixels));
  expect(told).toEqual([]);
  it.state.height = 460;
  it.turn();
  it.turn();
  expect(told).toEqual([340]);
  it.state.height = 800;
  it.turn();
  expect(told).toEqual([340, 0]);
  stop();
  expect(it.listeners.size).toBe(0);
});

test('zoomed in by hand nothing is covered', () => {
  const told: number[] = [];
  const it = view(400);
  it.state.scale = 2;
  onCovered(el, it.asView, (pixels) => void told.push(pixels));
  expect(told).toEqual([]);
  expect(covered(300, { offsetTop: 100, height: 400 })).toBe(0);
});
