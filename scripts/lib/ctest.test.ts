import { describe, expect, test } from 'bun:test';
import { mkdirSync, mkdtempSync, readdirSync, readFileSync, rmSync, writeFileSync } from 'node:fs';
import { tmpdir } from 'node:os';
import { join } from 'node:path';
import { bareBox } from './bare-box';
import {
  caseNames,
  casesIn,
  ctestArgs,
  ctestStep,
  e2eSelection,
  narrowed,
  needTestedLabels,
  onlyBuilt,
  untestedLabels,
} from './ctest';
import { ScriptExit } from './exit';
import { fakeRunner } from './fake-runner';
import { Steps } from './log';

const shown = (tests: { name: string; labels?: string[] }[]): string =>
  JSON.stringify({
    kind: 'ctestInfo',
    tests: tests.map((t) => ({
      name: t.name,
      command: ['/b/lol_tests', t.name],
      properties: t.labels === undefined ? [] : [{ name: 'LABELS', value: t.labels }],
    })),
  });

test('a module label no test carries is named, so an untested module is never green', () => {
  const json = shown([
    { name: 'net: a', labels: ['net'] },
    { name: 'store: b', labels: ['store', 'slow'] },
    { name: 'lol_e2e_tests_NOT_BUILT' },
  ]);
  expect(untestedLabels(json, ['net', 'proc', 'store'])).toEqual(['proc']);
  expect(untestedLabels(json, ['net'])).toEqual([]);
});

test('the gate refuses green for a selected module with no test, and names it', async () => {
  const { run } = fakeRunner(() => ({ stdout: shown([{ name: 'net: a', labels: ['net'] }]) }));
  const got = await needTestedLabels(run, '/r', 'debug', ['net', 'proc'], 'bin/test').catch(
    (e: unknown) => e,
  );
  expect(got).toBeInstanceOf(ScriptExit);
  expect((got as ScriptExit).code).toBe(1);
  expect((got as ScriptExit).message).toContain('[proc]');
  expect(await needTestedLabels(run, '/r', 'debug', ['net'], 'bin/test')).toBeUndefined();
});

test("a module whose only cases the run's filter leaves out is untested: red", async () => {
  // store has a slow case only; bin/test --changed excludes slow, so store would go untested.
  const { run, calls } = fakeRunner((argv) => ({
    stdout: argv.includes('-LE')
      ? shown([{ name: 'net: a', labels: ['net'] }])
      : shown([
          { name: 'net: a', labels: ['net'] },
          { name: 'store: b', labels: ['store', 'slow'] },
        ]),
  }));
  const got = await needTestedLabels(run, '/r', 'debug', ['net', 'store'], 'bin/test', [
    '-LE',
    'slow|e2e|fuzz',
  ]).catch((e: unknown) => e);
  expect((got as ScriptExit).message).toContain('[store]');
  expect(calls.at(-1)).toContain('-LE');
  expect(await needTestedLabels(run, '/r', 'debug', ['net', 'store'], 'bin/check')).toBeUndefined();
});

describe('narrowed: a module where only test files changed runs those files', () => {
  const slow = { name: 'app walk: a minute', labels: ['app', 'slow'] };
  const kept = [
    { name: 'app title: a', labels: ['app'] },
    { name: 'app title: "b", quoted', labels: ['app'] },
    { name: 'app worktree: slow to run', labels: ['app'] },
    { name: 'net: a', labels: ['net'] },
  ];
  const title =
    'TEST_CASE("app title: a", "[app]") {}\nTEST_CASE("app title: \\"b\\", quoted", "[app]") {}';
  const pick = (modules: string[], files: Record<string, string>) =>
    narrowed(shown([slow, ...kept]), shown(kept), modules, new Map(Object.entries(files)));

  test('the cases of the file, and every case of a module that changed otherwise', () => {
    expect(pick([], { 'tests/app_title_test.cpp': title })).toEqual({
      modules: [],
      select: ['-I', '0,0,0,1,2'],
    });
    expect(pick(['net'], { 'tests/app_title_test.cpp': title }).select).toEqual([
      '-I',
      '0,0,0,1,2,4',
    ]);
  });

  test('a case the run leaves out does not make the file run its whole module', () => {
    const source = `${title}\nTEST_CASE("app walk: a minute", "[app][slow]") {}`;
    expect(pick([], { 'tests/app_title_test.cpp': source }).select).toEqual(['-I', '0,0,0,1,2']);
  });

  test('a module that runs whole anyway is not narrowed', () => {
    expect(pick(['app'], { 'tests/app_title_test.cpp': title })).toEqual({
      modules: ['app'],
      select: ['-L', '^(app)$'],
    });
  });

  test('whatever cannot be told by name runs the whole module, never nothing', () => {
    for (const source of [
      `${title}\nTEST_CASE("app title: ctest does not list it", "[app]") {}`,
      `${title}\nSCENARIO("no name of its own", "[app]") {}`,
      'TEST_CASE("app walk: a minute", "[app][slow]") {}', // which the inner loop leaves out
      '// no case at all',
    ])
      expect(pick(['net'], { 'tests/app_title_test.cpp': source })).toEqual({
        modules: ['app', 'net'],
        select: ['-L', '^(app|net)$'],
      });
  });
});

test('a target the run did not build is not graded: its _NOT_BUILT placeholder is excluded', () => {
  expect(ctestArgs(['-LE', 'slow|e2e'], ['lol_tests', 'lol'])).toEqual([
    '-LE',
    'slow|e2e',
    '-E',
    '_NOT_BUILT$',
    '--no-tests=error',
  ]);
});

test("the caller's own selection built everything: nothing is excluded, an empty one is red", () => {
  expect(ctestArgs(['-R', 'embed'], undefined)).toEqual(['-R', 'embed', '--no-tests=error']);
});

test('every module under src/lol/ has a tagged test case, so its label selects something', () => {
  const root = join(import.meta.dir, '..', '..');
  const modules = readdirSync(join(root, 'src', 'lol'), { withFileTypes: true }).flatMap((e) =>
    e.isDirectory() ? [e.name] : e.name.endsWith('.cpp') ? [e.name.replace(/\.cpp$/, '')] : [],
  );
  const dirs = [join(root, 'tests'), join(root, 'tests', 'e2e')];
  const text = dirs
    .flatMap((d) =>
      readdirSync(d)
        .filter((f) => f.endsWith('_test.cpp'))
        .map((f) => readFileSync(join(d, f), 'utf8')),
    )
    .join('\n');
  const tagged = (m: string): boolean =>
    new RegExp(`TEST_CASE(_METHOD)?\\([^)]*"[^"]*\\[${m}\\]`).test(text);
  expect(modules.filter((m) => !tagged(m))).toEqual([]);
});

test("a file's Catch2 case names, literals joined across lines, escapes undone", () => {
  const src = [
    'TEST_CASE("e2e: one", "[e2e]") {}',
    'TEST_CASE("e2e: two, split "',
    '          "over \\"lines\\"",',
    '          "[e2e][slow]") {}',
    '  // TEST_CASE("e2e: commented out", "[e2e]") {}',
  ].join('\n');
  expect(caseNames(src)).toEqual(['e2e: one', 'e2e: two, split over "lines"']);
  expect(caseNames('TEST_CASE_METHOD(Fixture, "e2e: method", "[e2e]") {}')).toEqual([
    'e2e: method',
  ]);
});

test('a file whose cases cannot all be named runs the whole e2e suite, slow cases too', async () => {
  const root = mkdtempSync(join(tmpdir(), 'lol-ctest-'));
  try {
    mkdirSync(join(root, 'tests', 'e2e'), { recursive: true });
    // A changed [slow] SCENARIO: excluding slow would leave the very case changed ungraded.
    writeFileSync(
      join(root, 'tests/e2e/s_test.cpp'),
      'SCENARIO("e2e: a story", "[e2e][slow]") {}\n',
    );
    const { run } = fakeRunner(() => ({ stdout: shown([]) }));
    const select = await e2eSelection(run, root, 'debug', ['tests/e2e/s_test.cpp'], 'bin/test', []);
    expect(select).toEqual(['-L', 'e2e']);
  } finally {
    rmSync(root, { recursive: true, force: true });
  }
});

test('cases a file registers by hand are cases caseNames cannot name: the whole suite runs', async () => {
  // tests/e2e/replay_test.cpp makes a case per recorded file; its one TEST_CASE only counts them.
  const { run } = fakeRunner(() => ({ stdout: shown([]) }));
  const root = join(import.meta.dir, '..', '..');
  const file = 'tests/e2e/replay_test.cpp';
  expect(await e2eSelection(run, root, 'debug', [file], 'bin/check', [])).toEqual(['-L', 'e2e']);
});

test('the ctest numbers of named cases; a case ctest does not list is reported', () => {
  const json = shown([{ name: 'net: a' }, { name: 'e2e/e2e: one' }, { name: 'e2e/e2e: two' }]);
  expect(casesIn(json, 'e2e/', ['e2e: two', 'e2e: one', 'e2e: gone'])).toEqual({
    numbers: [2, 3],
    missing: ['e2e: gone'],
  });
});

test('a changed e2e file runs exactly its cases; one ctest does not list is red', async () => {
  const root = mkdtempSync(join(tmpdir(), 'lol-ctest-'));
  try {
    mkdirSync(join(root, 'tests', 'e2e'), { recursive: true });
    writeFileSync(join(root, 'tests/e2e/a_test.cpp'), 'TEST_CASE("e2e: two", "[e2e]") {}\n');
    writeFileSync(join(root, 'tests/e2e/b_test.cpp'), 'TEST_CASE("e2e: new", "[e2e]") {}\n');
    const kept = [{ name: 'net: a' }, { name: 'e2e/e2e: one' }, { name: 'e2e/e2e: two' }];
    const { run } = fakeRunner((argv) => {
      if (argv.includes('-E')) return { stdout: shown(kept) };
      if (argv.includes('-R')) return { stdout: shown([]) };
      return { stdout: shown([{ name: 'lol_tests_NOT_BUILT' }, ...kept]) };
    });
    const pick = (scope: readonly string[] | 'all', filters: readonly string[]) =>
      e2eSelection(run, root, 'debug', scope, 'bin/test', filters).catch((e: unknown) => e);
    expect(await pick(['tests/e2e/a_test.cpp'], onlyBuilt([]))).toEqual(['-I', '0,0,0,3']);
    const unknown = await pick(['tests/e2e/b_test.cpp'], []);
    expect((unknown as ScriptExit).message).toContain('"e2e: new"');
    const none = await pick(['tests/e2e/a_test.cpp'], ['-R', 'no-match']);
    expect((none as ScriptExit).message).toContain('-R no-match leaves out every e2e case');
    expect(await pick('all', [])).toEqual(['-L', 'e2e', '-LE', 'slow']);
  } finally {
    rmSync(root, { recursive: true, force: true });
  }
});

test('a red case is rerun alone: "passes alone: flaky" or "fails alone too", and the step stays red', async () => {
  const logs = mkdtempSync(join(tmpdir(), 'lol-ctest-rerun-'));
  try {
    const out: string[] = [];
    const { run, calls } = fakeRunner((argv) => {
      if (argv.includes('-R')) return argv.at(-1)?.includes('pid') ? {} : { code: 8 };
      return {
        code: 8,
        stdout: [
          'The following tests FAILED:',
          // A newer ctest (CI's) appends the case's labels.
          '\t  7 - tools: bash [prints] its pid (Failed) tools slow',
          '\t 12 - net: a timeout (Timeout)',
          'Errors while running CTest',
        ].join('\n'),
      };
    });
    const steps = new Steps({
      script: 'bin/check',
      root: logs,
      run,
      env: { LOL_LOGS: logs },
      write: (t) => out.push(t),
    });
    const argv = ['ctest', '--preset', 'asan'];
    const got = await ctestStep(steps, run, logs, 'asan', 'asan tests', argv, {
      bareBox: true,
    }).catch((e: unknown) => e);
    expect((got as ScriptExit).code).toBe(1);
    // In the step's conditions too: else what fails for them alone would be called flaky.
    const box = bareBox([]);
    expect(calls.map((c) => c.slice(c.indexOf('sh'), c.indexOf('ctest')))).toEqual([box, box, box]);
    const reruns = calls.filter((c) => c.includes('-R')).map((c) => c.at(-1));
    expect(reruns).toEqual(['^tools: bash \\[prints\\] its pid$', '^net: a timeout$']);
    const text = out.join('');
    expect(text).toContain('tools: bash [prints] its pid: passes alone: flaky');
    expect(text).toContain('net: a timeout: fails alone too');
    expect(readFileSync(join(logs, 'reruns.txt'), 'utf8')).toBe(
      'tools: bash [prints] its pid: passes alone: flaky\nnet: a timeout: fails alone too\n',
    );
  } finally {
    rmSync(logs, { recursive: true, force: true });
  }
});
