import { describe, expect, test } from 'bun:test';
import {
  type Box,
  distance,
  down,
  FIRST,
  follows,
  grown,
  MOST,
  nearEnd,
  nearTop,
  rangeOf,
  reportTop,
  STEP,
  up,
  type Window,
} from './window';

const drawn = (window: Window, length: number): number => {
  const { start, end } = rangeOf(window, length);
  return end - start;
};

describe('what is drawn', () => {
  test('of nothing, nothing', () => {
    expect(rangeOf(FIRST, 0)).toEqual({ start: 0, end: 0 });
    expect(up(FIRST, 0)).toEqual({ top: 0, bottom: 0 });
  });

  test('all the way up and down a long run, never more than the most, and every block once', () => {
    const length = 6000;
    let window = FIRST;
    let lowest = length;
    for (let turn = 0; turn < 200; turn++) {
      const before = rangeOf(window, length);
      window = up(window, length);
      const now = rangeOf(window, length);
      expect(now.start).toBeLessThanOrEqual(before.start);
      // What was on screen stays: it lies at the edge that grows.
      expect(now.end).toBeGreaterThan(before.start);
      expect(drawn(window, length)).toBeLessThanOrEqual(MOST);
      lowest = Math.min(lowest, now.start);
    }
    expect(lowest).toBe(0);
    for (let turn = 0; turn < 200; turn++) window = down(window);
    expect(rangeOf(window, length)).toEqual({ start: length - MOST, end: length });
  });

  test('who follows sees the end, and what lies far above is let go', () => {
    let window = FIRST;
    for (let length = 40; length < 2000; length += 7) {
      window = grown(window, 7, true);
      expect(rangeOf(window, length).end).toBe(length);
      expect(drawn(window, length)).toBeLessThanOrEqual(MOST);
    }
    expect(grown({ top: 41, bottom: 0 }, -3, true)).toEqual({ top: STEP, bottom: 0 });
  });

  test('for who reads above, the same blocks stay drawn while more come', () => {
    const window = { top: 300, bottom: 80 };
    const next = grown(window, 5, false);
    expect(rangeOf(next, 1005)).toEqual(rangeOf(window, 1000));
    // Just above the end what comes is drawn, until it is too much.
    expect(grown({ top: 50, bottom: 0 }, 5, false)).toEqual({ top: 55, bottom: 0 });
    expect(grown({ top: MOST, bottom: 0 }, 5, false)).toEqual({ top: MOST + 5, bottom: 5 });
  });
});

describe('where the reader is', () => {
  const box = (top: number, content = 2000): Box => ({ top, height: 500, content });

  test('scrolling up leaves the end, growing content does not', () => {
    expect(follows(true, 1500, box(1400))).toBe(false);
    expect(follows(true, 1500, box(1500, 2600))).toBe(true);
    expect(follows(false, 900, box(1000))).toBe(false);
    expect(follows(false, 1300, box(1460))).toBe(true);
  });

  test('the edges are near before they are there', () => {
    expect(distance(box(1500))).toBe(0);
    expect(distance(box(1600))).toBe(0);
    expect([nearTop(box(700)), nearTop(box(800))]).toEqual([true, false]);
    expect([nearEnd(box(700)), nearEnd(box(800))]).toEqual([false, true]);
  });

  test('a long report is read from its head, a short one shows whole', () => {
    expect(reportTop(box(0), 900)).toBe(900);
    expect(reportTop(box(0), 1800)).toBe(1500);
    expect(reportTop({ top: 0, height: 500, content: 300 }, 100)).toBe(0);
  });
});
