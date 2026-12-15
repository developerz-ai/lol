// bin/ci <leg>: run one CI leg locally, exactly. The compiler, the bin/check stages and the tidy
// shard come from that leg's line in .github/workflows/ci.yml, so the two cannot drift.

import { readFileSync } from 'node:fs';
import { join } from 'node:path';
import { flagBool, onlyFlags, parseArgs } from './lib/args';
import { run } from './lib/exec';
import { EXIT, main, refuse, usage } from './lib/exit';
import { needCxx } from './lib/toolchain';
import { type Leg, parseLegs } from './lib/workflow';

export const HELP = `Usage: bin/ci <leg> [--any-compiler] | bin/ci --list
  --list           the legs, one per line
  <leg>            e.g. gcc-14, clang-19, tidy-1, or a script job: revert-guard [<pr>]
  --any-compiler   grade with the C++23 compiler bin/setup picks when the leg's is not installed
                   (it says so: the result is then not the leg's)

The tidy scope follows CI's rule: everything on main, the change against origin/main on a branch.
One thing can still differ: CI checks the PR merged into the current main, so a file main added
since your merge base that includes a header you changed is linted there and not here (rebase onto
origin/main first for an exact match). clang-format and clang-tidy are pinned to CI's LLVM major
(scripts/lib/llvm.ts): bin/check refuses (75) another one rather than grade with it.

Exit codes: bin/check's (0 green · 75 refused: a tool or the leg's compiler is missing · other:
red) · 64 no such leg or bad usage`;

export const WORKFLOW = '.github/workflows/ci.yml';

/** CI jobs that are one bin/ script rather than a bin/check leg (ci-parity.test.ts holds them). */
export const CI_SCRIPT_JOBS: Readonly<Record<string, string>> = {
  'revert-guard': 'bin/revert-guard',
};

export interface Plan {
  readonly argv: readonly string[];
  readonly env: Readonly<Record<string, string>>;
}

/** What bin/check is run with for a leg. */
export const planFor = (leg: Leg, cxx = leg.cxx, cc = leg.cc): Plan => ({
  argv: ['bin/check', ...leg.args],
  env: { CC: cc, CXX: cxx, LOL_TIDY_SHARD: leg.shard },
});

if (import.meta.main) {
  await main(async () => {
    const args = parseArgs(process.argv.slice(2), ['list', 'any-compiler']);
    onlyFlags(args, ['list', 'any-compiler']);
    if (args.flags.has('help')) {
      process.stdout.write(`${HELP}\n`);
      return EXIT.ok;
    }
    const root = join(import.meta.dir, '..');
    const legs = parseLegs(readFileSync(join(root, WORKFLOW), 'utf8'));
    if (flagBool(args, 'list')) {
      process.stdout.write(
        `${[...legs.map((l) => l.name), ...Object.keys(CI_SCRIPT_JOBS)].join('\n')}\n`,
      );
      return EXIT.ok;
    }
    const name = args.positional[0];
    const script = name === undefined ? undefined : CI_SCRIPT_JOBS[name];
    if (script !== undefined) {
      process.stderr.write(`bin/ci: ${name} = ${script}\n`);
      return Bun.spawn([script, ...args.positional.slice(1)], {
        cwd: root,
        stdio: ['inherit', 'inherit', 'inherit'],
      }).exited;
    }
    const leg = legs.find((l) => l.name === name);
    if (args.positional.length !== 1 || leg === undefined) {
      throw usage(
        `bin/ci: no leg ${name ?? '(none given)'} in ${WORKFLOW}; legs: ${legs.map((l) => l.name).join(' ')}`,
      );
    }
    let plan = planFor(leg);
    const probe = await needCxx(run, 'bin/ci', { CXX: leg.cxx }).catch(() => undefined);
    if (probe === undefined) {
      if (!flagBool(args, 'any-compiler')) {
        throw refuse(
          `bin/ci: leg ${leg.name} needs ${leg.cxx}: sudo apt-get install -y ${leg.cxx.replace('clang++', 'clang')} (or --any-compiler)`,
        );
      }
      const local = await needCxx(run, 'bin/ci', { ...process.env, CXX: undefined });
      process.stderr.write(
        `bin/ci: ${leg.cxx} is not installed; grading ${leg.name} with ${local.cxx} instead: not the leg's result\n`,
      );
      plan = planFor(leg, local.cxx, local.cc);
    }
    process.stderr.write(
      `bin/ci: ${leg.name} = ${Object.entries(plan.env)
        .map(([k, v]) => `${k}=${v}`)
        .join(' ')} ${plan.argv.join(' ')}\n`,
    );
    const child = Bun.spawn([...plan.argv], {
      cwd: root,
      env: { ...process.env, ...plan.env },
      stdio: ['inherit', 'inherit', 'inherit'],
    });
    return child.exited;
  });
}
