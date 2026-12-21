import { expect, test } from 'bun:test';
import { ScriptExit } from './lib/exit';
import { e2eArgs, testArgs } from './test';

test('a typo of --changed is bad usage, not a ctest argument after a full build', () => {
  for (const typo of ['--chnged', '--changd', '--change', '--chagned']) {
    const got = (() => {
      try {
        return testArgs([typo]);
      } catch (e) {
        return e;
      }
    })();
    expect(got).toBeInstanceOf(ScriptExit);
    expect((got as ScriptExit).code).toBe(64);
    expect((got as ScriptExit).message).toContain('--changed');
  }
});

test('--changed and ctest arguments pass; ctest long flags are not typos', () => {
  expect(testArgs(['--changed', '-R', 'x'])).toEqual({ changed: true, ctest: ['-R', 'x'] });
  expect(testArgs(['--output-on-failure', '-L', 'net'])).toEqual({
    changed: false,
    ctest: ['--output-on-failure', '-L', 'net'],
  });
  expect(testArgs([])).toEqual({ changed: false, ctest: [] });
});

test("--changed with ctest arguments: the caller's filters narrow the e2e cases too", () => {
  // bin/test --changed -R no-match with only an e2e file changed: -R reaches ctest, and
  // --no-tests=error makes the empty intersection red.
  expect(e2eArgs(['-I', '0,0,0,3'], ['-R', 'no-match'])).toEqual([
    '-I',
    '0,0,0,3',
    '-R',
    'no-match',
  ]);
});
