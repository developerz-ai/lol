import { describe, expect, test } from 'bun:test';
import type { Sample } from '@web/protocol';
import { linePath, partAt, sampleAt, spanOf, topOf } from './history';

const at = (seconds: number, cpu: number): Sample => ({
  at: seconds * 1000,
  cpu,
  mem: 0,
  rx: 0,
  tx: 0,
});
const cpu = (sample: Sample): number => sample.cpu;

describe('a line', () => {
  test('of nothing or of one point is no line', () => {
    expect(spanOf([])).toBeUndefined();
    expect(linePath([at(1, 5)], cpu, 100)).toBe('');
    expect(sampleAt([at(1, 5)], 0.5)).toBeUndefined();
    expect(partAt([at(1, 5)], at(1, 5))).toBe(1);
  });

  test('of a few seconds does not pretend to be a whole history', () => {
    expect(linePath([at(0, 50), at(30, 100)], cpu, 100)).toBe('M50 50L100 0');
  });

  test('stays in its box whatever the numbers are', () => {
    expect(linePath([at(0, -5), at(60, 50), at(120, 170)], cpu, 100)).toBe('M0 100L50 50L100 0');
  });
});

test('the scale ends a little above the highest, and is not blown up for a quiet machine', () => {
  expect(topOf([at(0, 200)], cpu, 100)).toBeCloseTo(220);
  expect(topOf([], cpu, 100)).toBeCloseTo(110);
});

test('a pointer finds the sample next to it, and the sample its place', () => {
  const samples = [at(0, 1), at(60, 2), at(120, 3)];
  expect(sampleAt(samples, 0.1)?.cpu).toBe(1);
  expect(sampleAt(samples, 0.6)?.cpu).toBe(2);
  expect(sampleAt(samples, 1)?.cpu).toBe(3);
  expect(partAt(samples, at(60, 2))).toBe(0.5);
});
