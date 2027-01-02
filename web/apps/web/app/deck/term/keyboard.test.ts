import { expect, test } from 'bun:test';
import { keepInSight, onKeyboard, type Seen, tellStyles } from './keyboard';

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
const page = new EventTarget();

test('a browser without a visual viewport tells of no keyboard', () => {
  const told: unknown[] = [];
  onKeyboard(
    null,
    page,
    () => 800,
    (seen) => void told.push(seen),
  )();
  expect(told).toEqual([]);
});

test('a page enlarged by the browser has parts of pixels, and no keyboard', () => {
  const told: (Seen | null)[] = [];
  const it = view(500.4);
  onKeyboard(
    it.asView,
    page,
    () => 501,
    (seen) => void told.push(seen),
  );
  expect(told).toEqual([null]);
});

test('the field one types in is brought back, and nothing else is', () => {
  let brought = 0;
  const focused = (isField: boolean) =>
    ({ matches: () => isField, scrollIntoView: () => void brought++ }) as unknown as Element;
  keepInSight(null);
  keepInSight(focused(false));
  expect(brought).toBe(0);
  keepInSight(focused(true));
  expect(brought).toBe(1);
});

test('the styles hear of a keyboard, and that it is gone', () => {
  const told: unknown[] = [];
  const root = { setProperty: (...one: unknown[]) => void told.push(one) };
  tellStyles(root, { offsetTop: 280, height: 360 });
  tellStyles(root, null);
  expect(told).toEqual([
    ['--seen', '360px'],
    ['--seen-from', '280px'],
    ['--seen', null],
    ['--seen-from', null],
  ]);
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
