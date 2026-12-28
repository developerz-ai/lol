import { expect, test } from '@ultimat3/testing';
import { MOST_TALL, Track } from './track';

const VIEW = 600;
/** A million rows, and as many as a database can have. */
const WHOLES = [28_000_000, 2_800_000_000];

test('what a browser can hold is scrolled as it is', () => {
  const track = new Track(2_800_000, VIEW);
  expect([track.box, track.isShort]).toEqual([2_800_000, false]);
  track.scrolled(1_000_000);
  expect([track.top, track.isNearFalseEnd]).toEqual([1_000_000, false]);
  // Where a phone lets it swing past its ends.
  track.scrolled(-50);
  expect(track.top).toBe(0);
  track.scrolled(9e9);
  expect(track.top).toBe(2_800_000 - VIEW);
  expect(track.go(5000)).toBe(5000);
  expect(track.go(9e9)).toBe(2_800_000 - VIEW);
  // Rows that all are in sight.
  expect(new Track(100, VIEW).go(50)).toBe(0);
});

test('of more rows than a browser can hold the first and the last are reached, by the bar too', () => {
  for (const whole of WHOLES) {
    const track = new Track(whole, VIEW);
    expect([track.box, track.isShort]).toEqual([MOST_TALL, true]);
    track.scrolled(MOST_TALL - VIEW);
    expect(track.top).toBe(whole - VIEW);
    track.scrolled(0);
    expect(track.top).toBe(0);
    // Near them a pixel is a pixel.
    expect(track.go(70)).toBe(70);
    expect(track.go(whole - VIEW - 70)).toBe(MOST_TALL - VIEW - 70);
    track.scrolled((MOST_TALL - VIEW) / 2);
    expect(Math.round(track.top)).toBe((whole - VIEW) / 2);
    // Every place has rows of its own, further down than those of the one before.
    const tops = Array.from({ length: 80 }, (_, at) => {
      const each = new Track(whole, VIEW);
      each.scrolled((at + 1) * 99_000);
      return each.top;
    });
    expect(tops).toEqual(tops.toSorted((a, b) => a - b));
    expect(new Set(tops).size).toBe(80);
  }
});

test('a wheel moves the rows by as much as it says, wherever one is', () => {
  for (const whole of WHOLES) {
    const track = new Track(whole, VIEW);
    track.go(whole / 3);
    const { top, place } = track;
    track.scrolled(place + 120);
    track.scrolled(place + 240);
    expect(Math.round(track.top - top)).toBe(240);
    // Afterwards the bar is put where they are, and they stay.
    const after = track.go(track.top);
    expect(after).toBeLessThan(place + 240);
    expect(Math.round(track.top - top)).toBe(240);
  }
});

test('whoever goes on by the wheel comes to the ends, and not to where the box ends before', () => {
  const [, whole = 0] = WHOLES;
  for (const [from, by] of [
    [300_000, -500],
    [whole - 300_000, 500],
  ] as const) {
    const track = new Track(whole, VIEW);
    let place = track.go(from);
    const isNear = (): boolean => track.isNearFalseEnd;
    let turns = 0;
    for (let step = 0; step < 700; step += 1) {
      place = Math.max(0, Math.min(MOST_TALL - VIEW, place + by));
      track.scrolled(place);
      if (!isNear()) continue;
      turns += 1;
      place = track.go(track.top);
      expect(isNear()).toBe(false);
    }
    expect(track.top).toBe(by < 0 ? 0 : whole - VIEW);
    expect(turns).toBeGreaterThan(0);
    expect(turns).toBeLessThan(5);
  }
});
