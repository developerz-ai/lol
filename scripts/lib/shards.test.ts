import { describe, expect, test } from 'bun:test';
import { join } from 'node:path';
import { testPresetEnv } from './cmake';
import type { Runner } from './exec';
import { fakeRunner } from './fake-runner';
import {
  casesRun,
  runShards,
  type Shard,
  shardArgv,
  shardCount,
  shardsOf,
  shortfall,
  splitCtest,
} from './shards';

/** Which shard an argv is for. */
const indexOf = (argv: readonly string[]): string => argv[argv.indexOf('--shard-index') + 1] ?? '';

const plain = (n: number): Shard[] =>
  Array.from({ length: n }, (_, k) => ({ spec: '~[slow]', k, n }));

describe('shardCount', () => {
  test('a bad count is NaN, so the gate refuses it instead of running unsharded', () => {
    expect(Number.isNaN(shardCount('x'))).toBe(true);
    expect(Number.isNaN(shardCount('-2'))).toBe(true);
    expect(Number.isNaN(shardCount('04'))).toBe(true);
  });
  test('unset, empty or 0 is off; a count is a count', () => {
    expect(shardCount(undefined)).toBeUndefined();
    expect(shardCount('')).toBeUndefined();
    expect(shardCount('0')).toBeUndefined();
    expect(shardCount('8')).toBe(8);
  });
});

describe('splitCtest', () => {
  test('the unit cases go to the shards, the e2e suite to its stage, the rest keeps its number', () => {
    const labels = (...value: string[]) => [{ name: 'LABELS', value }];
    const json = JSON.stringify({
      tests: [
        { name: 'a', command: ['/b/lol_tests', 'case a'], properties: labels('net', 'slow') },
        { name: 'e2e/x', command: ['/b/tests/e2e/lol_e2e_tests', 'x'], properties: labels('e2e') },
        // A unit case may carry the e2e tag: its binary decides.
        { name: 'b', command: ['/b/lol_tests', 'case b'], properties: labels('agent', 'e2e') },
        { name: 'version_flag', command: ['/b/lol', '-v'] },
        { name: 'no command (a DISABLED test)' },
      ],
    });
    expect(splitCtest(json)).toEqual({
      binary: '/b/lol_tests',
      unitCases: 2,
      slowCases: 1,
      others: [4, 5],
    });
  });
  test('a [nightly] case is counted in the nightly run alone', () => {
    const labels = (...value: string[]) => [{ name: 'LABELS', value }];
    const json = JSON.stringify({
      tests: [
        { name: 'a', command: ['/b/lol_tests', 'a'], properties: labels('net', 'slow') },
        { name: 'b', command: ['/b/lol_tests', 'b'], properties: labels('net', 'nightly', 'slow') },
        { name: 'c', command: ['/b/lol_tests', 'c'] },
      ],
    });
    expect(splitCtest(json)).toMatchObject({ unitCases: 2, slowCases: 1, others: [] });
    expect(splitCtest(json, true)).toMatchObject({ unitCases: 3, slowCases: 2, others: [] });
  });
  test('no unit case at all is reported as such', () => {
    expect(splitCtest('{"tests":[]}').binary).toBeUndefined();
  });
});

test('the [slow] cases are sliced apart and start first; every case is in one slice', () => {
  const shards = shardsOf(3, 10, 2);
  expect(shards.map((s) => `${s.spec} ${s.k}/${s.n}`)).toEqual([
    '[slow]~[nightly] 0/2',
    '[slow]~[nightly] 1/2',
    '~[slow]~[nightly] 0/3',
    '~[slow]~[nightly] 1/3',
    '~[slow]~[nightly] 2/3',
  ]);
  expect(shardsOf(4, 2, 0, true).map((s) => `${s.spec} ${s.k}/${s.n}`)).toEqual([
    '~[slow] 0/2',
    '~[slow] 1/2',
  ]);
});

test('a shard is a slice of one shuffled order, the same in every run', () => {
  expect(shardArgv('/b/lol_tests', { spec: '~[slow]', k: 2, n: 8 })).toEqual([
    '/b/lol_tests',
    '~[slow]',
    '--order',
    'rand',
    '--rng-seed',
    '1',
    '--shard-count',
    '8',
    '--shard-index',
    '2',
    '--min-duration',
    '5',
  ]);
});

test("the asan test preset's sanitizer options reach the shards", () => {
  const env = testPresetEnv(join(import.meta.dir, '..', '..'), 'asan');
  expect(env['ASAN_OPTIONS']).toContain('detect_leaks=1');
  expect(testPresetEnv(join(import.meta.dir, '..', '..'), 'nope')).toEqual({});
});

test("a shard's case count comes from Catch2's summary, either form; none is 0", () => {
  expect(casesRun('...\nAll tests passed (1557 assertions in 203 test cases)\n')).toBe(203);
  expect(casesRun('test cases:  203 |  202 passed | 1 failed\n')).toBe(203);
  expect(casesRun('Segmentation fault')).toBe(0);
  // A process that a test forked, and a signal ended, says how far the run was at that time.
  const forked = 'SIGTERM\ntest cases:   64 |   63 passed | 1 failed\n';
  expect(casesRun(`${forked}All tests passed (9 assertions in 109 test cases)\n`)).toBe(109);
});

describe('runShards', () => {
  test('a hung shard is killed at its timeout and is red, with its output so far', async () => {
    const seen: (number | undefined)[] = [];
    const { run } = fakeRunner((argv, options) => {
      seen.push(options.timeoutMs);
      return indexOf(argv) === '1'
        ? { code: 124, timedOut: true, stdout: 'in case X\n' }
        : { stdout: 'All tests passed (3 assertions in 2 test cases)\n' };
    });
    const v = await runShards(run, '/b/lol_tests', plain(2), 5000);
    expect(seen).toEqual([5000, 5000]);
    expect(v.failed).toEqual([2]);
    expect(v.report).toContain('shard 2/2 (~[slow]): timed out after 5s');
    expect(v.report).toContain('in case X');
  });

  test('a hung shard ends the run at once: the one beside it is stopped, none starts', async () => {
    const started: string[] = [];
    const result = { code: 0, stdout: '', stderr: '', timedOut: false, ms: 0 };
    const run: Runner = (argv, options) => {
      started.push(indexOf(argv));
      if (indexOf(argv) === '0')
        return Promise.resolve({ ...result, code: 124, timedOut: true, stdout: 'in case X\n' });
      // Runs until it is stopped: were it waited for, this test would never end.
      return new Promise((resolve) => {
        options?.signal?.addEventListener('abort', () => resolve({ ...result, code: 130 }));
      });
    };
    const v = await runShards(run, '/b/lol_tests', plain(3), 5000, 2);
    expect(started).toEqual(['0', '1']);
    expect(v.failed).toEqual([1]);
    expect(v.report).toContain('in case X');
    expect(v.report).toContain('shard 2/3: stopped or not started, as shard 1 timed out');
    expect(v.report).toContain('shard 3/3: stopped or not started, as shard 1 timed out');
  });

  test('a green shard is its summary, and the cases that took long', async () => {
    const stdout =
      'noise\n12.345 s: a long case\nmore\n\nAll tests passed (1 assertion in 1 test case)\n';
    const { run } = fakeRunner(() => ({ stdout }));
    const v = await runShards(run, '/b/lol_tests', plain(1));
    expect(v.report.split('\n').slice(1)).toEqual([
      '12.345 s: a long case',
      'All tests passed (1 assertion in 1 test case)',
      '',
    ]);
  });

  test('a shard whose cases all skipped passes; cases add up', async () => {
    const { run } = fakeRunner(() => ({ code: 4, stdout: 'test cases: 3 | 3 skipped\n' }));
    const v = await runShards(run, '/b/lol_tests', plain(2));
    expect(v.failed).toEqual([]);
    expect(v.cases).toBe(6);
  });
});

test('shards that ran fewer cases than ctest lists are red: a case was lost, not passed', async () => {
  // A binary that runs 3 of the 4 listed cases (one shard died before its summary counted).
  const { run } = fakeRunner((argv) =>
    indexOf(argv) === '0'
      ? { stdout: 'All tests passed (5 assertions in 3 test cases)\n' }
      : { stdout: 'All tests passed (0 assertions in 0 test cases)\n' },
  );
  const v = await runShards(run, '/b/lol_tests', plain(2));
  expect(shortfall(v.cases, 4)).toBe('the shards ran 3 test cases, ctest lists 4: 1 never ran');
  expect(shortfall(4, 4)).toBeUndefined();
  expect(shortfall(5, 4)).toBeUndefined();
});

test('more shards than slots: at most `slots` run at once, every shard runs once', async () => {
  let live = 0;
  let peak = 0;
  const seen: string[] = [];
  const run: Runner = async (argv) => {
    live += 1;
    peak = Math.max(peak, live);
    seen.push(indexOf(argv));
    await Bun.sleep(1);
    live -= 1;
    return {
      code: 0,
      stdout: 'All tests passed (1 assertion in 1 test case)\n',
      stderr: '',
      timedOut: false,
      ms: 0,
    };
  };
  const v = await runShards(run, '/b/lol_tests', plain(12), 5000, 4);
  expect(peak).toBe(4);
  expect(seen.sort((a, b) => Number(a) - Number(b))).toEqual(
    Array.from({ length: 12 }, (_, k) => String(k)),
  );
  expect(v.cases).toBe(12);
  expect(v.report.indexOf('shard 1/12')).toBeLessThan(v.report.indexOf('shard 12/12'));
});
