import { expect, test } from 'bun:test';
import { covered, onCovered, onKeyboard, type Seen } from './keyboard';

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
const page = new EventTarget();

test('a browser without a visual viewport covers nothing it could tell', () => {
  const told: number[] = [];
  onCovered(el, null, page, (pixels) => void told.push(pixels))();
  expect(told).toEqual([]);
});

test('the keyboard opens and closes', () => {
  const told: number[] = [];
  const it = view(800);
  const stop = onCovered(el, it.asView, page, (pixels) => void told.push(pixels));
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

test('a list on a page that the phone makes smaller after it said so is not covered', () => {
  const told: number[] = [];
  const it = view(460);
  let bottom = 800;
  const list = { getBoundingClientRect: () => ({ bottom }) } as HTMLElement;
  onCovered(list, it.asView, page, (pixels) => void told.push(pixels));
  bottom = 460;
  page.dispatchEvent(new Event('resize'));
  expect(told).toEqual([340, 0]);
});

test('zoomed in by hand nothing is covered', () => {
  const told: number[] = [];
  const it = view(400);
  it.state.scale = 2;
  onCovered(el, it.asView, page, (pixels) => void told.push(pixels));
  expect(told).toEqual([]);
  expect(covered(300, { offsetTop: 100, height: 400 })).toBe(0);
});

test('a page that the phone makes smaller, after it said how much is to be seen, has all it has', () => {
  const told: (Seen | null)[] = [];
  const it = view(800);
  let height = 800;
  const stop = onKeyboard(
    it.asView,
    page,
    () => height,
    (seen) => void told.push(seen),
  );
  it.state.height = 480;
  it.turn();
  expect(told).toEqual([null, { offsetTop: 0, height: 480 }]);
  height = 480;
  page.dispatchEvent(new Event('resize'));
  expect(told.at(-1)).toBeNull();
  stop();
  page.dispatchEvent(new Event('resize'));
  expect(told).toHaveLength(3);
  expect(it.listeners.size).toBe(0);
});

test('what the browser moves into sight is where the page is', () => {
  const told: (Seen | null)[] = [];
  const it = view(480);
  onKeyboard(
    it.asView,
    page,
    () => 800,
    (seen) => void told.push(seen),
  );
  it.state.offsetTop = 320;
  it.turn();
  it.state.scale = 2;
  it.turn();
  expect(told).toEqual([{ offsetTop: 0, height: 480 }, { offsetTop: 320, height: 480 }, null]);
});
