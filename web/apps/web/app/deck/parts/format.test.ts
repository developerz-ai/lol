import { describe, expect, test } from 'bun:test';
import { bytes, count, decimal, duration, percent, rate, share } from './format';

describe('sizes', () => {
  test.each([
    [-5, '0B'],
    [0, '0B'],
    [1023, '1,023B'],
    [1024, '1kB'],
    [850 * 1024 ** 2, '850MB'],
    [5.24 * 1024 ** 3, '5.2GB'],
    [23.4 * 1024 ** 3, '23GB'],
    [2 * 1024 ** 5, '2,048TB'],
  ])('%p bytes are %p', (value, text) => {
    expect(bytes('en', value)).toBe(text);
  });
  test('a rate says a second, and tells 1.2 megabytes from 2', () => {
    expect(rate('en', 2048)).toBe('2kB/s');
    expect(rate('en', 1.5 * 1024 ** 2)).toBe('1.5MB/s');
    expect(rate('en', 15.5 * 1024 ** 2)).toBe('16MB/s');
  });
});

describe('times', () => {
  test.each([
    [-3, '0s'],
    [40, '40s'],
    [59.6, '1m'],
    [34 * 60, '34m'],
    [3600, '1h'],
    [4800, '1h 20m'],
    [2 * 3600 - 10, '2h'],
    [3 * 86_400 + 4 * 3600, '3d 4h'],
  ])('%p seconds are %p', (value, text) => {
    expect(duration('en', value)).toBe(text);
  });
});

test('a share of nothing known is nothing, and never more than all', () => {
  expect(share({ used: 5, total: 0 })).toBe(0);
  expect(share({ used: 15, total: 10 })).toBe(100);
  expect(share({ used: 1, total: 3 })).toBe(33);
});

test('numbers follow the reader', () => {
  expect(percent('en', 72.4)).toBe('72%');
  expect(count('en', 658_800)).toBe('658.8K');
  expect(decimal('en', 1)).toBe('1.0');
  expect(decimal('de', 1.25, 2)).toBe('1,25');
});
