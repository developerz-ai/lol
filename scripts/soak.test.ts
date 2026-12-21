// bin/soak: its options and the figures it lifts from the test's log.

import { expect, test } from 'bun:test';
import { readFileSync } from 'node:fs';
import { join } from 'node:path';
import { ScriptExit } from './lib/exit';
import { figures, HELP, soakOptions } from './soak';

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

test('the help says what CI runs, as the tests have it', () => {
  const e2e = join(import.meta.dir, '..', 'tests', 'e2e');
  const fallback = (file: string, name: string): string | undefined =>
    new RegExp(`return ${name} > 0 \\? ${name} : ([\\d']+);`).exec(
      readFileSync(join(e2e, file), 'utf8'),
    )?.[1];
  expect(HELP).toContain(`CI runs ${fallback('soak_test.cpp', 'steps')})`);
  expect(fallback('scale_test.cpp', 'lines')).toBe("20'000");
  expect(HELP).toContain('(CI: 20k)');
});

test('help wins wherever it stands', () => {
  expect(soakOptions(['--steps', '500', '--help'])).toBeUndefined();
  expect(soakOptions(['-h'])).toBeUndefined();
});

test("lifts each test's figures from the log", () => {
  const log =
    'Randomness seeded\n  soak: 300 steps; RSS 9000 → 9100 KiB\nok\n  scale: 3 PRs of 100000 lines\n';
  expect(figures(log)).toBe('soak: 300 steps; RSS 9000 → 9100 KiB · scale: 3 PRs of 100000 lines');
  expect(figures('nothing here')).toBeUndefined();
});
