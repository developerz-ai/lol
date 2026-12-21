// bin/test: the inner loop. Debug build (PCH when on, a ccache shared by every worktree, mold),
// then the fast tests. Builds and test runs queue through heavy on a shared box by themselves.

import { availableParallelism } from 'node:os';
import { join } from 'node:path';
import { refuseNearMiss } from './lib/args';
import { build, configure } from './lib/cmake';
import { ctestArgs, ctestStep, e2eSelection, needTestedLabels } from './lib/ctest';
import { run } from './lib/exec';
import { EXIT, main } from './lib/exit';
import { Git } from './lib/git';
import { ctestResult, Steps } from './lib/log';
import { e2eScope, FAST, targetsFor, testScope } from './lib/scope';
import { jobs, needCxx, needTools, needVcpkg } from './lib/toolchain';

export const HELP = `Usage: bin/test [--changed] [ctest args]
  (none)       every test but the slow, e2e and fuzz-corpus ones: -LE "slow|e2e|fuzz"
  --changed    only the modules changed against origin/main (committed or not), plus every module
               whose sources include a changed header; every fast test when a changed file
               belongs to no module (src/main.cpp, CMake, prompts/, ...); slow and e2e skipped;
               a change no test can see (docs, bin/, scripts/) builds nothing; a changed
               tests/e2e/*_test.cpp builds lol_e2e_tests and runs that file's cases (every e2e
               case but the slow ones when the e2e harness or fixtures changed)
Builds only what the run grades: lol_tests for module labels; lol_tests, lol and the kernel bench
for the fast tests; everything when you pass ctest args. A selection that matches nothing, or a
module label no test carries, is red: a change is never green untested.
  ctest args   passed through, e.g. bin/test -R embed · bin/test -L concurrency

Output: one summary line with each step's time and the ccache hit rate; on failure the error lines.
Full logs in tmp/lol/test/last/ (one dir per run; LOL_VERBOSE=1 streams them).

Exit codes: 0 pass · 64 bad usage (a near miss of --changed) · 75 a tool, vcpkg or a C++23 compiler is missing · other: build or test failure`;

const SCRIPT = 'bin/test';

/** --changed (first), then ctest's arguments; a near miss of --changed is exit 64. */
export function testArgs(argv: readonly string[]): { changed: boolean; ctest: string[] } {
  refuseNearMiss(argv, ['--changed']);
  const changed = argv[0] === '--changed';
  return { changed, ctest: argv.slice(changed ? 1 : 0) };
}

/** The e2e cases' ctest selection: the caller's filters narrow it too, never ignored. */
export const e2eArgs = (select: readonly string[], argv: readonly string[]): string[] => [
  ...select,
  ...argv,
];

if (import.meta.main) {
  await main(async () => {
    if (process.argv[2] === '-h' || process.argv[2] === '--help') {
      process.stdout.write(`${HELP}\n`);
      return EXIT.ok;
    }
    const { changed, ctest: argv } = testArgs(process.argv.slice(2));
    const root = join(import.meta.dir, '..');
    needTools(SCRIPT, ['cmake', 'ninja', 'git']);
    const steps = new Steps({ script: SCRIPT, root, run });

    // The scope comes first: a change no test can see builds nothing.
    let select: string[] = [];
    let labels: readonly string[] = [];
    let fast = true;
    let e2e: readonly string[] | 'all' = [];
    if (changed) {
      const git = new Git(run, root);
      const base = await git.changeBase();
      if (base === undefined) {
        steps.note('no merge base with origin/main: every module');
      } else {
        const files = await git.changedFiles(base);
        const deleted = await git.deletedFiles(base);
        const scope = testScope(files, await git.sources(), deleted);
        e2e = e2eScope(files, deleted);
        if (scope.kind === 'none' && e2e.length === 0) {
          await steps.summary('green', 'no module changed: nothing built, no tests run');
          return EXIT.ok;
        }
        if (scope.kind === 'none') fast = false;
        else if (scope.kind === 'all') steps.note(`${scope.because}: every fast test`);
        else {
          labels = scope.labels;
          select = ['-L', `^(${labels.join('|')})$`];
        }
      }
    }
    const userArgs = argv.length > 0 && !changed;
    const chosen = userArgs ? argv : [...FAST, ...select, ...argv];
    const fastTargets = fast ? (targetsFor(chosen, userArgs) ?? []) : [];
    const targets = userArgs
      ? undefined
      : e2e.length > 0
        ? [...fastTargets, 'lol_e2e_tests']
        : fastTargets;

    needVcpkg(SCRIPT);
    const cxx = await needCxx(run, SCRIPT);
    await steps.markCcache();
    await configure(steps, root, 'debug', cxx);
    await build(steps, root, 'debug', targets ?? []);
    const ctest = (picked: readonly string[]): string[] => [
      'ctest',
      '--preset',
      'debug',
      '-j',
      String(jobs(process.env, availableParallelism())),
      ...ctestArgs(picked, targets),
    ];
    const passed: string[] = [];
    if (fast) {
      await needTestedLabels(run, root, 'debug', labels, SCRIPT, [...FAST, ...argv]);
      await ctestStep(steps, run, root, 'debug', 'tests', ctest(chosen), {
        cwd: root,
        heavy: true,
      });
      passed.push((await ctestResult(steps.logFor('tests') ?? '')).passed);
    }
    const e2eSelect = await e2eSelection(run, root, 'debug', e2e, SCRIPT);
    if (e2e.length > 0 && e2eSelect !== undefined) {
      // An empty intersection with the caller's filters is red (--no-tests=error).
      await ctestStep(steps, run, root, 'debug', 'e2e tests', ctest(e2eArgs(e2eSelect, argv)), {
        cwd: root,
        heavy: true,
      });
      passed.push(`e2e ${(await ctestResult(steps.logFor('e2e tests') ?? '')).passed}`);
    }
    await steps.summary('green', passed.join(' · '));
    return EXIT.ok;
  });
}
