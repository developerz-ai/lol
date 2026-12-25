import { expect, test } from 'bun:test';
import { mkdirSync, writeFileSync } from 'node:fs';
import { join } from 'node:path';
import { Checkout } from './lib/checkout-fixture';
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

test('bin/test --changed: a new case in one test file runs that file, a source its module', async () => {
  using at = new Checkout();
  const git = (...args: string[]) => Bun.spawnSync(['git', '-C', at.root, ...args]);
  const file = (path: string, text: string): void => {
    mkdirSync(join(at.root, path, '..'), { recursive: true });
    writeFileSync(join(at.root, path), text);
  };
  file('.gitignore', '/build/\n/tmp/\n/calls\n/tools/\n');
  file('src/lol/app/title.cpp', '');
  git('init', '-q');
  git('add', '-A');
  git('-c', 'user.name=t', '-c', 'user.email=t@example.com', 'commit', '-qm', 'base');
  git('update-ref', 'refs/remotes/origin/main', 'HEAD');
  const tests = ['app title: old', 'app title: new', 'app worktree: long'].map((name) => ({
    name,
    properties: [{ name: 'LABELS', value: ['app'] }],
  }));
  at.tool(
    'ctest',
    `case "$*" in *--show-only*) echo '${JSON.stringify({ tests })}'; exit ;; esac
echo "ctest $*" >> '${at.root}/calls'; echo '100% tests passed, 0 tests failed out of 1'`,
  );
  const ran = async (): Promise<string> => {
    const got = await at.run('test', ['--changed']);
    expect(got.err).toContain('bin/test: green');
    expect(got.code).toBe(0);
    expect(at.calls().at(-2)).toContain('--target lol_tests --');
    return at.calls().at(-1) ?? '';
  };
  file(
    'tests/app_title_test.cpp',
    'TEST_CASE("app title: old", "[app]") {}\nTEST_CASE("app title: new", "[app]") {}\n',
  );
  expect(await ran()).toContain(' -LE slow|e2e|fuzz -I 0,0,0,1,2 ');
  file('src/lol/app/title.cpp', 'int changed;');
  expect(await ran()).toContain(' -LE slow|e2e|fuzz -L ^(app)$ ');
});
