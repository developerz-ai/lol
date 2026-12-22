import { expect, test } from 'bun:test';
import { evalTests, ranCases, slices } from './eval-tests';
import type { ScriptExit } from './lib/exit';
import { fakeRunner, type Handler } from './lib/fake-runner';

const ids = Array.from({ length: 10 }, (_, i) => `test_x.T.test_${i}`);
const listing: Handler = (argv) =>
  argv[1] === '-c'
    ? { stdout: `${ids.join('\n')}\n` }
    : { stderr: `....\nRan ${argv.length - 3} tests in 0.1s\n\nOK\n` };

test('every case is in exactly one slice, neighbours apart', () => {
  const cut = slices(ids, 4);
  expect(cut.flat().sort()).toEqual([...ids].sort());
  expect(cut[0]).toEqual(['test_x.T.test_0', 'test_x.T.test_4', 'test_x.T.test_8']);
  expect(slices(ids, 40).length).toBe(ids.length);
});

test('all cases run: green, and it says how many', async () => {
  const { run, calls } = fakeRunner(listing);
  expect(await evalTests(run, '/r', 2, () => {})).toEqual({ cases: 10, slices: 8 });
  expect(calls.length).toBe(9);
});

test('a failed slice is red with its output; the others still run', async () => {
  let said = '';
  const { run, calls } = fakeRunner((argv, o) =>
    argv.includes('test_x.T.test_3')
      ? { code: 1, stderr: 'FAIL: test_3\nRan 1 test in 0.1s\n' }
      : listing(argv, o),
  );
  const error = (await evalTests(run, '/r', 2, (t) => {
    said += t;
  }).catch((e: unknown) => e)) as ScriptExit;
  expect(error.message).toBe('eval-tests: 1 of 8 slices failed');
  expect(said).toContain('FAIL: test_3');
  expect(calls.length).toBe(9);
});

test('a slice that dies before its summary, or an empty listing, is red: nothing was graded', async () => {
  const silent = fakeRunner((argv, o) => (argv[1] === '-c' ? listing(argv, o) : {})).run;
  const none = fakeRunner(() => ({ stdout: '' })).run;
  for (const [run, why] of [
    [silent, '0 cases ran of the 10 listed'],
    [none, '0 cases ran of the 0 listed'],
  ] as const) {
    const error = (await evalTests(run, '/r', 2, () => {}).catch((e: unknown) => e)) as ScriptExit;
    expect(error.message).toContain(why);
  }
});

test("unittest's summary line, singular and plural", () => {
  expect(ranCases('Ran 1 test in 0.001s')).toBe(1);
  expect(ranCases('..\nRan 89 tests in 186.973s\n\nOK (skipped=2)')).toBe(89);
  expect(ranCases('Killed')).toBe(0);
});
