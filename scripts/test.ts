// bin/test: the inner loop. Debug build (PCH when on, a ccache shared by every worktree, mold),
// then the fast tests. Builds and test runs queue through heavy on a shared box by themselves.

import { readFileSync } from 'node:fs';
import { availableParallelism } from 'node:os';
import { join } from 'node:path';
import { refuseNearMiss } from './lib/args';
import { build, configure, provenCxx, useSeat } from './lib/cmake';
import {
  ctestArgs,
  ctestStep,
  e2eSelection,
  listTests,
  narrowed,
  needTestedLabels,
  onlyBuilt,
} from './lib/ctest';
import { run } from './lib/exec';
import { EXIT, main, usage } from './lib/exit';
import { Git } from './lib/git';
import { Holds } from './lib/holds';
import { moduleOf } from './lib/includes';
import { ctestResult, Steps } from './lib/log';
import { e2eScope, FAST, targetsFor, testScope } from './lib/scope';
import { jobs, needCxx, needTools, needVcpkg } from './lib/toolchain';

export const HELP = `Usage: bin/test [--changed] [ctest args]
  (none)       every test but the slow, e2e and fuzz-corpus ones: -LE "slow|e2e|fuzz"
  --changed    only the modules changed against origin/main (committed or not), plus every module
               whose sources include a changed header; of a module where only test files changed,
               those files' cases; every fast test when a changed file belongs to no module
               (src/main.cpp, CMake, prompts/, ...); slow and e2e skipped;
               a change no test here can see (docs, bin/, scripts/, web/: bin/check <its paths>
               runs web/'s own) builds nothing; a changed
               tests/e2e/*_test.cpp builds lol_e2e_tests and runs that file's cases (every e2e
               case but the slow ones when the e2e harness or fixtures changed)
Builds only what the run grades: lol_tests for module labels; lol_tests and lol for the fast tests;
everything when you pass ctest args. A selection that matches nothing, or a module label no test
carries, is red: a change is never green untested.
  ctest args   passed through, e.g. bin/test -R embed · bin/test -L concurrency

The tests' TMPDIR is a directory of this run's own, on /dev/shm when it is writable, runs programs
and has 2 GiB free, else in the system temp dir; the summary line says which. It is removed when
the run ends, red or green.
Several agents in one checkout share the build dir: a second run waits for the first, then compiles
only what changed since. LOL_SEAT=<name> builds apart, in build/debug@<name>, and logs under
tmp/lol/test@<name>/: for a run that nobody should wait for (a soak, other flags).

Output: one summary line with each step's time and the ccache hit rate; on failure the error lines.
Full logs in tmp/lol/test/last/ (one dir per run; LOL_VERBOSE=1 streams them).

Exit codes: 0 pass · 64 bad usage (a near miss of --changed, --changed with -I, -U or
--rerun-failed, a bad LOL_SEAT) · 75 a tool, vcpkg or a C++23 compiler is missing · other: build or test failure`;

const SCRIPT = 'bin/test';

/** What picks ctest's cases by number or by an earlier run: --changed does that itself. */
const PICKS = ['-I', '--tests-information', '-U', '--union', '--rerun-failed'];

/** --changed (first), then ctest's arguments; a near miss of --changed is exit 64, and so is an
 * argument that picks the cases in its place. */
export function testArgs(argv: readonly string[]): { changed: boolean; ctest: string[] } {
  refuseNearMiss(argv, ['--changed']);
  const changed = argv[0] === '--changed';
  const pick = changed ? argv.find((a) => PICKS.includes(a)) : undefined;
  if (pick !== undefined)
    throw usage(`${SCRIPT}: --changed picks the cases itself; without it, ${pick} may`);
  return { changed, ctest: argv.slice(changed ? 1 : 0) };
}

/** A file of unit tests: nothing includes it, so only its own cases can tell it changed. */
export const isUnitTest = (file: string): boolean =>
  /^tests\/[^/]+_test\.cpp$/.test(file) && moduleOf(file) !== undefined;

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
    const steps = new Steps({ script: `${SCRIPT}${useSeat(SCRIPT)}`, root, run });
    using holds = new Holds({ script: SCRIPT, root, run, steps });

    // The scope comes first: a change no test can see builds nothing.
    /** Whole modules, and test files whose module changed in nothing else; undefined: every fast test. */
    let part: { modules: readonly string[]; files: readonly string[] } | undefined;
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
        const tests = files.filter(isUnitTest);
        const scope = testScope(
          files.filter((f) => !isUnitTest(f)),
          await git.sources(),
          deleted,
        );
        e2e = e2eScope(files, deleted);
        if (scope.kind === 'all') steps.note(`${scope.because}: every fast test`);
        else part = { modules: scope.kind === 'labels' ? scope.labels : [], files: tests };
        if (part !== undefined && part.modules.length + part.files.length === 0) {
          fast = false;
          if (e2e.length === 0) {
            await steps.summary('green', 'no module changed: nothing built, no tests run');
            return EXIT.ok;
          }
        }
      }
    }
    const userArgs = argv.length > 0 && !changed;
    const chosen = userArgs ? argv : [...FAST, ...argv];
    const fastTargets = fast
      ? (targetsFor(part === undefined ? chosen : ['-L'], userArgs) ?? [])
      : [];
    const targets = userArgs
      ? undefined
      : e2e.length > 0
        ? [...fastTargets, 'lol_e2e_tests']
        : fastTargets;

    needVcpkg(SCRIPT);
    const cxx = await needCxx(run, SCRIPT, process.env, provenCxx(root, 'debug'));
    await steps.markCcache();
    await holds.build('debug');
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
      let select: readonly string[] = [];
      if (part !== undefined) {
        const sources = part.files.map((f) => [f, readFileSync(join(root, f), 'utf8')] as const);
        const filters = [...chosen, ...onlyBuilt(targets)];
        const picked = narrowed(
          await listTests(run, root, 'debug', SCRIPT),
          await listTests(run, root, 'debug', SCRIPT, filters),
          part.modules,
          new Map(sources),
        );
        await needTestedLabels(run, root, 'debug', picked.modules, SCRIPT, filters);
        select = picked.select;
      }
      const options = { cwd: root, env: await holds.testEnv(), heavy: true };
      await ctestStep(steps, run, root, 'debug', 'tests', ctest([...chosen, ...select]), options);
      passed.push((await ctestResult(steps.logFor('tests') ?? '')).passed);
    }
    const e2eSelect = await e2eSelection(run, root, 'debug', e2e, SCRIPT, [
      ...argv,
      ...onlyBuilt(targets),
    ]);
    if (e2e.length > 0 && e2eSelect !== undefined) {
      // An empty intersection with the caller's filters is red (--no-tests=error).
      const options = { cwd: root, env: await holds.testEnv(), heavy: true };
      const picked = ctest(e2eArgs(e2eSelect, argv));
      await ctestStep(steps, run, root, 'debug', 'e2e tests', picked, options);
      passed.push(`e2e ${(await ctestResult(steps.logFor('e2e tests') ?? '')).passed}`);
    }
    await steps.summary('green', passed.join(' · '));
    return EXIT.ok;
  });
}
