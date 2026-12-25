import { afterEach, beforeEach, describe, expect, setDefaultTimeout, test } from 'bun:test';
import { mkdirSync, readFileSync, writeFileSync } from 'node:fs';
import { join } from 'node:path';
import { Checkout } from './lib/checkout-fixture';
import { ScriptExit } from './lib/exit';
import { e2eArgs, testArgs } from './test';

// Each case starts bin/ scripts: bun's 5 s are too few on a busy box. As in bin/check.
setDefaultTimeout(30_000);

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
  expect(testArgs(['-I', '1,2']).ctest).toEqual(['-I', '1,2']); // --changed alone refuses it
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

/** A checkout with a commit of `files` that origin/main has; the function it returns changes one. */
function committed(at: Checkout, files: Readonly<Record<string, string>>) {
  const file = (path: string, text: string): void => {
    mkdirSync(join(at.root, path, '..'), { recursive: true });
    writeFileSync(join(at.root, path), text);
  };
  file('.gitignore', '/build/\n/tmp/\n/calls\n/ran\n/tools/\n');
  for (const [path, text] of Object.entries(files)) file(path, text);
  for (const args of [
    ['init', '-q'],
    ['add', '-A'],
    ['-c', 'user.name=t', '-c', 'user.email=t@example.com', 'commit', '-qm', 'base'],
    ['update-ref', 'refs/remotes/origin/main', 'HEAD'],
  ])
    Bun.spawnSync(['git', '-C', at.root, ...args]);
  return file;
}

test('bin/test --changed: a new case in one test file runs that file, a source its module', async () => {
  using at = new Checkout();
  const file = committed(at, { 'src/lol/app/title.cpp': '' });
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

// The box's own ctest on a project of shell commands: only ctest can say which case a number means.
describe.skipIf(Bun.which('ctest') === null)('bin/test --changed runs the changed cases', () => {
  /** Listed as cmake/discover_tests.cmake does: the slow ones first. */
  const CASES: Readonly<Record<string, string>> = {
    lol_bench_NOT_BUILT: '',
    'net: slow': 'net;slow',
    'app: slow': 'app;slow',
    'net: one': 'net',
    'net: two': 'net',
    'store: a (b) [c] + $d': 'store',
    'store: other': 'store',
    'ui: one': 'ui',
    'ui: two': 'ui',
    'e2e/e2e: one': 'e2e',
    'e2e/e2e: two': 'e2e;slow',
    'e2e/e2e: three': 'e2e',
  };
  const STORE = 'TEST_CASE("store: a (b) [c] + $d", "[store]") {}\n';
  let at: Checkout;
  let file: ReturnType<typeof committed>;

  beforeEach(() => {
    at = new Checkout();
    file = committed(at, {
      'src/lol/net/a.cpp': '',
      'src/lol/store/a.cpp': '',
      'tests/store_kv_test.cpp': '',
      'CMakePresets.json': JSON.stringify({
        version: 3,
        configurePresets: [{ name: 'debug', generator: 'Ninja', binaryDir: 'build/debug' }],
        testPresets: [{ name: 'debug', configurePreset: 'debug' }],
      }),
    });
  });
  afterEach(() => at[Symbol.dispose]());

  /** What ran, in order, when `cases` are listed and those of `red` fail (once: `flaky`). */
  const ran = async (
    args: readonly string[],
    { cases = CASES, red = [] as string[], flaky = [] as string[] } = {},
  ) => {
    const log = join(at.root, 'ran');
    writeFileSync(log, '');
    const fails = (name: string): string =>
      flaky.includes(name)
        ? `[ $(grep -cxF "$0" '${log}') -gt 1 ]`
        : `exit ${red.includes(name) || name.endsWith('_NOT_BUILT') ? 1 : 0}`;
    file(
      'build/debug/CTestTestfile.cmake',
      Object.entries(cases)
        .map(
          ([name, labels]) =>
            `add_test([==[${name}]==] sh -c [==[echo "$0" >> '${log}'; ${fails(name)}]==] [==[${name}]==])
set_tests_properties([==[${name}]==] PROPERTIES LABELS "${labels}")\n`,
        )
        .join(''),
    );
    const { code, err } = await at.run('test', ['--changed', ...args]);
    return { code, err, ran: readFileSync(log, 'utf8').split('\n').slice(0, -1).sort() };
  };

  test('of a test file that changed, those and no others, and a broken one is red', async () => {
    file('tests/store_kv_test.cpp', STORE);
    const name = 'store: a (b) [c] + $d';
    expect(await ran([])).toMatchObject({ code: 0, ran: [name] });
    const broken = await ran([], { red: [name] });
    expect(broken).toMatchObject({ code: 1, ran: [name, name] }); // the second: alone
    expect(broken.err).toContain(`${name}: fails alone too`);
  });

  test('and all of a module whose source changed', async () => {
    file('tests/store_kv_test.cpp', STORE);
    file('src/lol/net/a.cpp', 'int changed;');
    expect((await ran([])).ran).toEqual(['net: one', 'net: two', 'store: a (b) [c] + $d']);
  });

  test("under the caller's own filters too, and never a case they shift the numbers to", async () => {
    file('tests/store_kv_test.cpp', STORE);
    const only = await ran(['-R', 'store|ui']);
    expect(only).toMatchObject({ code: 0, ran: ['store: a (b) [c] + $d'] });
    expect(await ran(['-R', 'ui'])).toMatchObject({ code: 1, ran: [] });
  });

  test('ctest arguments that pick cases by number themselves are bad usage', async () => {
    file('tests/store_kv_test.cpp', STORE);
    for (const args of [['-I', '1,2'], ['-U'], ['--rerun-failed']])
      expect(await ran(args)).toMatchObject({ code: 64, ran: [] });
  });

  test('of an e2e file, with another binary not built; one that is red runs again itself', async () => {
    file('tests/e2e/a_test.cpp', 'TEST_CASE("e2e: two", "[e2e][slow]") {}\n');
    const two = 'e2e/e2e: two';
    expect(await ran([])).toMatchObject({ code: 0, ran: [two] });
    const flaky = await ran([], { flaky: [two] });
    expect(flaky).toMatchObject({ code: 1, ran: [two, two] });
    expect(flaky.err).toContain(`${two}: passes alone: flaky`);
  });
});
