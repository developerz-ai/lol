// bin/soak: its options and the figures it lifts from the test's log.

import { expect, test } from 'bun:test';
import { ScriptExit } from './lib/exit';
import { figures, soakOptions } from './soak';

test('defaults to 3000 steps on the debug build', () => {
  expect(soakOptions([])).toEqual({ steps: 3000, preset: 'debug' });
});

test('takes steps and a preset', () => {
  expect(soakOptions(['--steps', '500', '--preset=release'])).toEqual({
    steps: 500,
    preset: 'release',
  });
});

test.each([
  [['--steps', 'many']],
  [['--steps', '299']],
  [['--steps', '9007199254740993']],
  [['--steps', '1e4']],
  [['--preset', 'asan']],
  [['--step', '500']],
  [['extra']],
])('refuses %p with exit 64', (argv) => {
  expect(() => soakOptions(argv)).toThrow(ScriptExit);
  try {
    soakOptions(argv);
  } catch (error) {
    expect((error as ScriptExit).code).toBe(64);
  }
});

test('help wins wherever it stands', () => {
  expect(soakOptions(['--steps', '500', '--help'])).toBeUndefined();
  expect(soakOptions(['-h'])).toBeUndefined();
});

test('lifts the figures line from the log', () => {
  const log = 'Randomness seeded\n  soak: 300 steps, 12 compactions; RSS 9000 → 9100 KiB\nok\n';
  expect(figures(log)).toBe('300 steps, 12 compactions; RSS 9000 → 9100 KiB');
  expect(figures('nothing here')).toBeUndefined();
});
