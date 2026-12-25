import { expect, test } from 'bun:test';
import { swung, touching } from './touch';

const stage = () => {
  const log: string[] = [];
  const timers: { fn: () => void; off: boolean }[] = [];
  const touch = touching(
    {
      scroll: (pixels) => void log.push(`scroll ${pixels}`),
      swing: (speed) => void log.push(`swing ${speed.toFixed(2)}`),
      still: () => void log.push('still'),
      hold: (at) => void log.push(`hold ${at.x},${at.y}`),
      extend: (to) => void log.push(`extend ${to.x},${to.y}`),
      held: () => void log.push('held'),
      pinch: (scale) => void log.push(`pinch ${scale}`),
      pinched: () => void log.push('pinched'),
    },
    (fn) => {
      const timer = { fn, off: false };
      timers.push(timer);
      return () => {
        timer.off = true;
      };
    },
  );
  return { touch, log, timers };
};
const at = (x: number, y: number) => ({ x, y });

test('a tap is the browser’s: it focuses, it follows a link', () => {
  const { touch, log, timers } = stage();
  touch.start([at(10, 10)], 0);
  expect(touch.move([at(12, 11)], 10)).toBe(true);
  expect(touch.end(0, 20)).toBe(false);
  expect(timers[0]?.off).toBe(true);
  expect(log).toEqual(['still']);
});

test('events without a finger or a beginning do nothing', () => {
  const { touch, log } = stage();
  touch.start([], 0);
  expect(touch.move([at(1, 1)], 1)).toBe(false);
  expect(touch.move([], 1)).toBe(false);
  expect(touch.end(0, 2)).toBe(false);
  expect(log).toEqual(['still']);
});

test('one finger scrolls, and a quick one swings on', () => {
  const { touch, log } = stage();
  touch.start([at(10, 200)], 0);
  touch.move([at(10, 180)], 16);
  touch.move([at(10, 150)], 32);
  touch.move([at(10, 110)], 48);
  expect(touch.end(0, 56)).toBe(true);
  // The way to the first move is slack: the text does not jump under the finger.
  expect(log).toEqual(['still', 'scroll 0', 'scroll 30', 'scroll 40', 'swing 1.61']);
});

test('a finger that rests before it leaves does not swing', () => {
  const { touch, log } = stage();
  touch.start([at(10, 200)], 0);
  touch.move([at(10, 150)], 16);
  touch.move([at(10, 100)], 32);
  touch.end(0, 400);
  expect(log.some((line) => line.startsWith('swing'))).toBe(false);
});

test('held still it selects, and a second finger does not disturb that', () => {
  const { touch, log, timers } = stage();
  touch.start([at(10, 20)], 0);
  timers[0]?.fn();
  touch.start([at(10, 20), at(50, 50)], 500);
  touch.move([at(60, 40)], 600);
  expect(touch.end(0, 700)).toBe(true);
  expect(log).toEqual(['still', 'hold 10,20', 'still', 'extend 60,40', 'held']);
});

test('two fingers change the size, and the one left over does nothing', () => {
  const { touch, log } = stage();
  touch.start([at(0, 0)], 0);
  touch.start([at(0, 0), at(0, 100)], 10);
  touch.move([at(0, 0), at(0, 150)], 20);
  expect(touch.end(1, 30)).toBe(true);
  expect(touch.move([at(0, 90)], 40)).toBe(true);
  expect(touch.end(0, 50)).toBe(true);
  expect(log).toEqual(['still', 'still', 'pinch 1.5', 'pinched']);
});

test('the browser takes the gesture away', () => {
  const { touch, log, timers } = stage();
  touch.start([at(0, 0)], 0);
  touch.cancel();
  expect(timers[0]?.off).toBe(true);
  expect(touch.move([at(0, 50)], 10)).toBe(false);
  expect(log).toEqual(['still']);
});

test('a swing slows down and ends', () => {
  const first = swung(2, 16);
  expect(first.pixels).toBeGreaterThan(31);
  expect(first.pixels).toBeLessThan(32);
  expect(first.speed).toBeLessThan(2);
  expect(swung(-0.02, 16).speed).toBe(0);
});
