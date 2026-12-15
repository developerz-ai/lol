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
  <leg>            e.g. gcc-14, clang-19, tidy-1
  --any-compiler   grade with the C++23 compiler bin/setup picks when the leg's is not installed
                   (it says so: the result is then not the leg's)

The tidy scope follows CI's rule: everything on main, the change against origin/main on a branch.
Two things can still differ: CI checks the PR merged into the current main, so a file main added
since your merge base that includes a header you changed is linted there and not here (rebase onto
origin/main first for an exact match); and clang-tidy's version: CI pins LLVM 19, bin/ci warns
when yours is another. A local pass is evidence for this machine's toolchain only.

Exit codes: bin/check's (0 green · 75 refused: a tool or the leg's compiler is missing · other:
red) · 64 no such leg or bad usage`;

export const WORKFLOW = '.github/workflows/ci.yml';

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
      process.stdout.write(`${legs.map((l) => l.name).join('\n')}\n`);
      return EXIT.ok;
    }
    const name = args.positional[0];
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
    if (leg.args.includes('tidy') && !leg.args.includes('--skip')) {
      const version = /version (\d+)/.exec((await run(['clang-tidy', '--version'])).stdout)?.[1];
      if (version !== undefined && version !== '19')
        process.stderr.write(
          `bin/ci: clang-tidy ${version} here, 19 in CI: a check new in ${version} can differ\n`,
        );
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
