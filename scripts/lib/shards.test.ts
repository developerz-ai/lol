import { describe, expect, test } from 'bun:test';
import { join } from 'node:path';
import { testPresetEnv } from './cmake';
import { fakeRunner } from './fake-runner';
import { casesRun, runShards, shardArgv, shardCount, splitCtest } from './shards';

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
  test('the unit cases go to the shards, everything else keeps its ctest number', () => {
    const json = JSON.stringify({
      tests: [
        { command: ['/b/lol_tests', 'case a', '--order decl'] },
        { command: ['/b/tests/e2e/lol_e2e_tests', 'e2e case'] },
        { command: ['/b/lol_tests', 'case b'] },
        { command: ['/b/lol', '-v'] },
        { name: 'no command (a DISABLED test)' },
      ],
    });
    expect(splitCtest(json)).toEqual({ binary: '/b/lol_tests', unitCases: 2, others: [2, 4, 5] });
  });
  test('no unit case at all is reported as such', () => {
    expect(splitCtest('{"tests":[]}').binary).toBeUndefined();
  });
});

test('a shard runs the cases in declaration order, as ctest does', () => {
  expect(shardArgv('/b/lol_tests', 2, 8)).toEqual([
    '/b/lol_tests',
    '--order',
    'decl',
    '--shard-count',
    '8',
    '--shard-index',
    '2',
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
});

describe('runShards', () => {
  test('a hung shard is killed at its timeout and is red, with its output so far', async () => {
    const seen: (number | undefined)[] = [];
    const { run } = fakeRunner((argv, options) => {
      seen.push(options.timeoutMs);
      return argv.at(-1) === '1'
        ? { code: 124, timedOut: true, stdout: 'in case X\n' }
        : { stdout: 'All tests passed (3 assertions in 2 test cases)\n' };
    });
    const v = await runShards(run, '/b/lol_tests', 2, 5000);
    expect(seen).toEqual([5000, 5000]);
    expect(v.failed).toEqual([2]);
    expect(v.report).toContain('shard 2/2: timed out after 5s');
    expect(v.report).toContain('in case X');
  });

  test('a shard whose cases all skipped passes; cases add up', async () => {
    const { run } = fakeRunner(() => ({ code: 4, stdout: 'test cases: 3 | 3 skipped\n' }));
    const v = await runShards(run, '/b/lol_tests', 2);
    expect(v.failed).toEqual([]);
    expect(v.cases).toBe(6);
  });
});
