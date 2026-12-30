// bin/ci <leg>: run one CI leg locally, exactly. The compiler, the bin/check stages and the tidy
// shard come from that leg's line in .github/workflows/ci.yml, so the two cannot drift.

import { existsSync, readFileSync } from 'node:fs';
import { join } from 'node:path';
import { scopeHere } from './ci-scope';
import { flagBool, onlyFlags, parseArgs } from './lib/args';
import type { CiScope } from './lib/ci-scope';
import { run } from './lib/exec';
import { EXIT, main, refuse, shutdown, usage } from './lib/exit';
import { needCxx } from './lib/toolchain';
import { type Leg, parseLegs, parseWebLegs, type WebLeg } from './lib/workflow';

export const HELP = `Usage: bin/ci <leg> [--any-compiler] | bin/ci --list
  --list           every leg and job, one per line: whether CI runs it for this change (against
                   origin/main, committed or not) and why (scripts/lib/ci-scope.ts, the module CI's
                   changes job asks); then the script and release jobs
  <leg>            e.g. gcc-14-1, tsan, tidy-1, web-unit, or a job of its own: lint, revert-guard [<pr>],
                   fuzz, macos (on whatever machine this is), or release-bench and release-budgets (release.yml's
                   bench and budgets jobs, on ci/build-musl.sh's binary)
                   Without its number, all of a stage that CI spreads over machines: gcc-14,
                   clang-19, tidy
  --any-compiler   grade with the C++23 compiler bin/setup picks when the leg's is not installed
                   (it says so: the result is then not the leg's)

A web leg is a part of web/'s gate; CI folds the parts into one verdict (its web-verdict job), which
bin/check --only web gives on one machine.
A tidy leg runs its shard of the scope as CI would for this change: tidy-k is shard k/n, n the
tidy legs this change needs (one per 40 files, at most 8).
The tidy scope follows CI's rule: everything on main, the change against origin/main on a branch.
One thing can still differ: CI checks the PR merged into the current main, so a file main added
since your merge base that includes a header you changed is linted there and not here (rebase onto
origin/main first for an exact match). clang-format and clang-tidy are pinned to CI's LLVM majors
(scripts/lib/llvm.ts, pinned-tools.ts): bin/check refuses (75) another one.

Exit codes: bin/check's (0 green · 75 refused: a tool or the leg's compiler is missing · other:
red) · 64 no such leg or bad usage`;

export const WORKFLOW = '.github/workflows/ci.yml';

/** CI jobs of their own, beside the legs, and what each runs (ci-parity.test.ts holds them). */
export const CI_SCRIPT_JOBS: Readonly<Record<string, readonly string[]>> = {
  lint: ['bin/check', '--only', 'public-tree,format,scripts'],
  'revert-guard': ['bin/revert-guard'],
  fuzz: ['ci/fuzz.sh'],
  macos: ['bin/test'],
};

/** The shipped binary release.yml's bench job grades (ci/build-musl.sh writes it). */
export const MUSL_BINARY = 'build/dist-linux/lol';

/** release.yml jobs bin/ci runs locally, exactly (ci-parity.test.ts compares the workflow). */
export const RELEASE_JOBS: Readonly<Record<string, readonly string[]>> = {
  'release-bench': ['bench/run.sh', '--budgets-only', '--lol', MUSL_BINARY],
  'release-budgets': ['bench/run.sh', '--budgets-only', '--memory', '--lol', MUSL_BINARY],
};

/** Runs what a job runs, attached to this terminal, and exits with its code; says what it runs. A
 * signal to this script stops it: SIGTERM, on which bin/check ends its own commands. */
export function passThrough(
  job: string,
  argv: readonly string[],
  root: string,
  env: Readonly<Record<string, string>> = {},
): Promise<number> {
  const shown = Object.entries(env).map(([k, v]) => `${k}=${v} `);
  process.stderr.write(`bin/ci: ${job} = ${shown.join('')}${argv.join(' ')}\n`);
  return Bun.spawn([...argv], {
    cwd: root,
    env: { ...process.env, ...env },
    stdio: ['inherit', 'inherit', 'inherit'],
    signal: shutdown.signal,
  }).exited;
}

export interface Plan {
  readonly argv: readonly string[];
  readonly env: Readonly<Record<string, string>>;
}

/** What bin/check is run with for a leg. */
export const planFor = (leg: Leg, cxx = leg.cxx, cc = leg.cc): Plan => ({
  argv: ['bin/check', ...leg.args],
  env: { CC: cc, CXX: cxx, LOL_TIDY_SHARD: leg.shard, LOL_TEST_PART: leg.part },
});

/** The leg of that name, or the whole of the stage whose legs are `<name>-1`, `<name>-2`, … */
export function legNamed(legs: readonly Leg[], name: string): Leg | undefined {
  const first = legs.find((l) => l.name === `${name}-1`);
  return (
    legs.find((l) => l.name === name) ??
    (first === undefined ? undefined : { ...first, name, shard: '1/1', part: '1/1' })
  );
}

/** What bin/check is run with for a leg of web/'s gate. */
export const webPlanFor = (leg: WebLeg): Plan => ({
  argv: ['bin/check', '--only', 'web'],
  env: { LOL_WEB_PART: leg.part },
});

/** bin/ci --list: each leg with CI's choice for this change and why, then the other jobs. */
export function listLines(scope: CiScope, webLegs: readonly WebLeg[]): string[] {
  const width = Math.max(...scope.legs.map((c) => c.leg.name.length), 'release-budgets'.length);
  const pad = (name: string): string => name.padEnd(width);
  return [
    ...scope.legs.map(
      (c) =>
        `${pad(c.leg.name)}  ${c.runs ? 'runs ' : 'skips'}  ${c.leg.name.startsWith('tidy-') && c.runs ? `shard ${c.leg.shard}: ` : ''}${c.why}`,
    ),
    ...webLegs.map(
      (l) => `${pad(l.name)}  ${scope.web.runs ? 'runs ' : 'skips'}  ${scope.web.why}: ${l.part}`,
    ),
    ...Object.keys(CI_SCRIPT_JOBS).map((j) => `${pad(j)}  job    a CI job of its own`),
    ...Object.keys(RELEASE_JOBS).map((j) => `${pad(j)}  job    release.yml`),
    `scope: ${scope.why}`,
  ];
}

if (import.meta.main) {
  await main(async () => {
    const args = parseArgs(process.argv.slice(2), ['list', 'any-compiler']);
    onlyFlags(args, ['list', 'any-compiler']);
    if (args.flags.has('help')) {
      process.stdout.write(`${HELP}\n`);
      return EXIT.ok;
    }
    const root = join(import.meta.dir, '..');
    const workflow = readFileSync(join(root, WORKFLOW), 'utf8');
    const legs = parseLegs(workflow);
    const webLegs = parseWebLegs(workflow);
    // CI's scope for this change: which legs run, and each tidy leg's shard of it.
    const env = { ...process.env, GITHUB_EVENT_NAME: process.env['GITHUB_EVENT_NAME'] ?? 'local' };
    const scope = await scopeHere(run, root, legs, env);
    if (flagBool(args, 'list')) {
      process.stdout.write(`${listLines(scope, webLegs).join('\n')}\n`);
      return EXIT.ok;
    }
    const name = args.positional[0] ?? '';
    const script = CI_SCRIPT_JOBS[name];
    if (script !== undefined)
      return passThrough(name, [...script, ...args.positional.slice(1)], root);
    const release = RELEASE_JOBS[name];
    if (release !== undefined) {
      if (!existsSync(join(root, MUSL_BINARY)))
        throw refuse(
          `bin/ci: ${name} grades ${MUSL_BINARY}: build it first: docker run --rm -v "$PWD:/src" -w /src -e LOL_VERSION=0.0.0-dev alpine:3.23 sh ci/build-musl.sh`,
        );
      return passThrough(name, release, root);
    }
    const web = webLegs.find((l) => l.name === name);
    if (web !== undefined && args.positional.length === 1) {
      const { argv, env } = webPlanFor(web);
      return passThrough(name, argv, root, env);
    }
    const leg = legNamed(legs, name);
    if (args.positional.length !== 1 || leg === undefined) {
      throw usage(
        `bin/ci: no leg ${name || '(none given)'} in ${WORKFLOW}; legs: ${[...legs, ...webLegs].map((l) => l.name).join(' ')}`,
      );
    }
    const choice = scope.legs.find((c) => c.leg.name === leg.name);
    if (choice !== undefined && !choice.runs)
      process.stderr.write(
        `bin/ci: CI skips ${leg.name} for this change (${choice.why}); running it as ci.yml lists it\n`,
      );
    const exact = choice?.runs === true ? choice.leg : leg;
    let plan = planFor(exact);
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
      plan = planFor(exact, local.cxx, local.cc);
    }
    return passThrough(leg.name, plan.argv, root, plan.env);
  });
}
