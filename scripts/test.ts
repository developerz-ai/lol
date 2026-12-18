// bin/test: the inner loop. Debug build (PCH when on, a ccache shared by every worktree, mold),
// then the fast tests. Builds and test runs queue through heavy on a shared box by themselves.

import { availableParallelism } from 'node:os';
import { join } from 'node:path';
import { build, configure } from './lib/cmake';
import { run } from './lib/exec';
import { EXIT, main } from './lib/exit';
import { Git } from './lib/git';
import { ctestResult, Steps } from './lib/log';
import { targetsFor, testScope } from './lib/scope';
import { jobs, needCxx, needTools, needVcpkg } from './lib/toolchain';

export const HELP = `Usage: bin/test [--changed] [ctest args]
  (none)       every test but the slow and e2e ones: -LE "slow|e2e"
  --changed    only the modules changed against origin/main (committed or not), plus every module
               whose sources include a changed header; every fast test when a changed file
               belongs to no module (src/main.cpp, CMake, prompts/, ...); slow and e2e skipped;
               a change no test can see (docs, bin/, scripts/) builds nothing
Builds only what the run grades: lol_tests for module labels; lol_tests, lol and the kernel bench
for the fast tests; everything when you pass ctest args.
  ctest args   passed through, e.g. bin/test -R embed · bin/test -L concurrency

Output: one summary line with each step's time and the ccache hit rate; on failure the error lines.
Full logs in tmp/lol/test/last/ (one dir per run; LOL_VERBOSE=1 streams them).

Exit codes: 0 pass · 75 a tool, vcpkg or a C++23 compiler is missing · other: build or test failure`;

const SCRIPT = 'bin/test';

/** What the fast tests run: every test but the slow and e2e ones. */
const FAST = ['-LE', 'slow|e2e'];

if (import.meta.main) {
  await main(async () => {
    let argv = process.argv.slice(2);
    if (argv[0] === '-h' || argv[0] === '--help') {
      process.stdout.write(`${HELP}\n`);
      return EXIT.ok;
    }
    const changed = argv[0] === '--changed';
    if (changed) argv = argv.slice(1);
    const root = join(import.meta.dir, '..');
    needTools(SCRIPT, ['cmake', 'ninja', 'git']);
    const steps = new Steps({ script: SCRIPT, root, run });

    // The scope comes first: a change no test can see builds nothing.
    let select: string[] = [];
    if (changed) {
      const git = new Git(run, root);
      const base = await git.changeBase();
      if (base === undefined) {
        steps.note('no merge base with origin/main: every module');
      } else {
        const scope = testScope(
          await git.changedFiles(base),
          await git.sources(),
          await git.deletedFiles(base),
        );
        if (scope.kind === 'none') {
          await steps.summary('green', 'no module changed: nothing built, no tests run');
          return EXIT.ok;
        }
        if (scope.kind === 'all') steps.note(`${scope.because}: every fast test`);
        else select = ['-L', `^(${scope.labels.join('|')})$`];
      }
    }
    const userArgs = argv.length > 0 && !changed;
    const ctestArgs = userArgs ? argv : [...FAST, ...select, ...argv];

    needVcpkg(SCRIPT);
    const cxx = await needCxx(run, SCRIPT);
    await steps.markCcache();
    await configure(steps, root, 'debug', cxx);
    await build(steps, root, 'debug', targetsFor(ctestArgs, userArgs) ?? []);
    await steps.step(
      'tests',
      [
        'ctest',
        '--preset',
        'debug',
        '-j',
        String(jobs(process.env, availableParallelism())),
        '--no-tests=ignore',
        ...ctestArgs,
      ],
      {
        cwd: root,
        heavy: true,
      },
    );
    const { passed } = await ctestResult(steps.logFor('tests') ?? '');
    await steps.summary('green', passed);
    return EXIT.ok;
  });
}
