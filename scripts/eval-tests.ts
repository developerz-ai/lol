// bun scripts/eval-tests.ts: the eval harness's own unit tests (evals/tests/, Python, no network,
// no model), as slices of its test cases side by side. By case and not by file: two of the five
// files hold 331 of the 347 s they took in turn on a busy box, so files side by side would still
// wait for one of them; the slices took 119 s, 4 at a time, on the same box.

import { availableParallelism } from 'node:os';
import { join } from 'node:path';
import { onlyFlags, parseArgs } from './lib/args';
import { type Runner, run } from './lib/exec';
import { EXIT, main, red } from './lib/exit';
import { jobs } from './lib/toolchain';

export const HELP = `Usage: bun scripts/eval-tests.ts
Runs evals/tests/test_*.py, one process per slice of the cases, LOL_JOBS (else the cores) at a time.
The bench stage of bin/check runs it. To run one: python3 -m unittest discover -s evals/tests -p test_judge.py

Exit codes: 0 every case ran and passed · 1 a slice failed, or fewer cases ran than there are`;

const TESTS = 'evals/tests';

/** Slices per worker: enough that a slice with the long cases does not end alone. */
const SLICES_PER_WORKER = 4;

/** A slice past this is stuck. */
const SLICE_TIMEOUT_MS = 10 * 60_000;

/** Prints the id of every case unittest discovers, one per line; a file that does not import is an
 * id too (unittest.loader._FailedTest.<file>), which fails when run. */
const LIST = `import sys, unittest
def walk(suite):
    for t in suite:
        if isinstance(t, unittest.TestSuite): walk(t)
        else: print(t.id())
walk(unittest.TestLoader().discover(sys.argv[1]))`;

/** Every n-th case from the k-th on: neighbours in a file, often alike in cost, are spread. */
export const slices = (ids: readonly string[], n: number): string[][] =>
  Array.from({ length: Math.min(n, ids.length) }, (_, k) => ids.filter((_, i) => i % n === k));

/** How many cases a unittest run's summary counts; 0 when it died before it. */
export const ranCases = (output: string): number =>
  Number(/^Ran (\d+) tests? in /m.exec(output)?.[1] ?? 0);

export interface Verdict {
  readonly cases: number;
  readonly slices: number;
}

/** Runs every case; throws red, with each failed slice's output on `write`, when one fails. */
export async function evalTests(
  runner: Runner,
  root: string,
  workers: number,
  write: (text: string) => void,
): Promise<Verdict> {
  const listed = await runner(['python3', '-c', LIST, TESTS], { cwd: root });
  if (listed.code !== 0) throw red(`eval-tests: cannot list the cases: ${listed.stderr.trim()}`);
  const ids = listed.stdout.split('\n').filter((l) => l !== '');
  const work = slices(ids, workers * SLICES_PER_WORKER);
  let next = 0;
  let cases = 0;
  let failed = 0;
  const worker = async (): Promise<void> => {
    for (let slice = work[next]; slice !== undefined; slice = work[next]) {
      next += 1;
      const r = await runner(['python3', '-m', 'unittest', ...slice], {
        cwd: root,
        env: { PYTHONPATH: join(root, TESTS) },
        timeoutMs: SLICE_TIMEOUT_MS,
      });
      cases += ranCases(r.stderr);
      if (r.code === 0) continue;
      failed += 1;
      write(`--- ${r.timedOut ? 'timed out' : `exit ${r.code}`}: ${slice.join(' ')}\n`);
      write(`${r.stdout}${r.stderr}\n`);
    }
  };
  await Promise.all(Array.from({ length: workers }, worker));
  if (failed > 0) throw red(`eval-tests: ${failed} of ${work.length} slices failed`);
  if (ids.length === 0 || cases < ids.length)
    throw red(`eval-tests: ${cases} cases ran of the ${ids.length} listed`);
  return { cases, slices: work.length };
}

if (import.meta.main) {
  await main(async () => {
    const args = parseArgs(process.argv.slice(2));
    onlyFlags(args, []);
    if (args.flags.has('help')) {
      process.stdout.write(`${HELP}\n`);
      return EXIT.ok;
    }
    const started = performance.now();
    const root = join(import.meta.dir, '..');
    const workers = jobs(process.env, availableParallelism());
    const v = await evalTests(run, root, workers, (t) => process.stdout.write(t));
    const secs = Math.round((performance.now() - started) / 1000);
    process.stdout.write(`eval-tests: ${v.cases} cases passed in ${v.slices} slices, ${secs}s\n`);
    return EXIT.ok;
  });
}
