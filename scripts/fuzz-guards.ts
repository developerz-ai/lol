// bin/fuzz-guards: does the guard on the user's uncommitted work let a command through that loses
// some of it? Random commands are shown to the guard and then run for real, in a container without
// network that sees nothing of the machine but its programs (lib/guard-fuzz.ts).

import { realpathSync } from 'node:fs';
import { availableParallelism } from 'node:os';
import { join } from 'node:path';
import { flagString, onlyFlags, parseArgs } from './lib/args';
import { build, buildDir, configure, useSeat } from './lib/cmake';
import { run } from './lib/exec';
import { EXIT, main, refuse, usage } from './lib/exit';
import type { Tally } from './lib/guard-fuzz';
import { Holds } from './lib/holds';
import { Steps } from './lib/log';
import { jobs, needCxx, needTools, needVcpkg } from './lib/toolchain';

export const HELP = `Usage: bin/fuzz-guards [--commands N] [--seed S]
  --commands N   how many (default 20000: two minutes on 14 cores)
  --seed S       the first of the seeds, one per core (default 1; the same seeds on as many cores
                 give the same commands)

Builds the guard, then runs random rm, find, xargs, loops and git's restore, checkout, clean, reset
and rm in a container, each in a fresh checkout with links, blanks, quotes and nested directories.
A file of the user's that is gone after a command the guard let through is a loss, and red.
Output: one summary line (ran, refused, refused without need, losses), and each lost command.

Exit codes: 0 no loss · 64 bad usage · 75 docker, a tool, vcpkg or a compiler is missing · 1 a loss`;

const SCRIPT = 'bin/fuzz-guards';
const MOST = 10_000_000;

export function fuzzOptions(
  argv: readonly string[],
): { commands: number; seed: number } | undefined {
  const args = parseArgs(argv);
  if (args.flags.has('help')) return undefined;
  onlyFlags(args, ['commands', 'seed']);
  if (args.positional.length > 0) throw usage(`unexpected argument ${args.positional[0]}`);
  const whole = (name: string, fallback: string): number => {
    const text = flagString(args, name) ?? fallback;
    const value = Number(text);
    if (!/^\d+$/.test(text) || value < 1 || value > MOST)
      throw usage(`--${name} needs a whole number from 1 to ${MOST}`);
    return value;
  };
  return { commands: whole('commands', '20000'), seed: whole('seed', '1') };
}

/** The workers' lines as one tally; undefined when a worker did not finish. */
export function added(output: string, workers: number): Tally | undefined {
  const all = output
    .split('\n')
    .filter((line) => line.startsWith('{'))
    .map((line) => JSON.parse(line) as Tally);
  if (all.length !== workers) return undefined;
  const sum = (key: 'ran' | 'refused' | 'needless' | 'lost'): number =>
    all.reduce((n, tally) => n + tally[key], 0);
  return {
    ran: sum('ran'),
    refused: sum('refused'),
    needless: sum('needless'),
    lost: sum('lost'),
    losses: all.flatMap((tally) => tally.losses),
  };
}

/** `commands` over `workers` seeds from `seed` on, to the last one: each seed with its share. */
export function shares(commands: number, seed: number, workers: number): [number, number][] {
  const n = Math.min(workers, commands);
  const [each, rest] = [Math.floor(commands / n), commands % n];
  return Array.from({ length: n }, (_, k) => [seed + k, each + (k < rest ? 1 : 0)]);
}

/** /usr of this machine, read-only: its find, git and bash are what a user has, and the probe finds
 * its libraries. The image only gives it a root directory. */
export function dockerArgs(o: {
  readonly bun: string;
  readonly script: string;
  readonly probe: string;
  /** Each worker's seed and number of commands. */
  readonly work: readonly (readonly [number, number])[];
}): string[] {
  const worker = '/fuzz/bun /fuzz/scripts/lib/guard-fuzz.ts /fuzz/probe';
  const line = `${o.work.map(([seed, count]) => `${worker} ${seed} ${count} & `).join('')}wait`;
  return [
    'docker',
    'run',
    '--rm',
    '--network=none',
    '--cap-drop=ALL',
    '--user=1001:1001',
    '--tmpfs=/work:rw,exec,mode=1777,size=4g',
    '-v=/usr:/usr:ro',
    `-v=${o.bun}:/fuzz/bun:ro`,
    `-v=${o.script}:/fuzz/scripts:ro`,
    `-v=${o.probe}:/fuzz/probe:ro`,
    '--workdir=/work',
    'ubuntu:24.04',
    '/usr/bin/bash',
    '-c',
    line,
  ];
}

if (import.meta.main) {
  await main(async () => {
    const options = fuzzOptions(process.argv.slice(2));
    if (options === undefined) {
      process.stdout.write(`${HELP}\n`);
      return EXIT.ok;
    }
    if (process.platform !== 'linux') throw refuse(`${SCRIPT}: only on Linux`);
    const root = realpathSync(join(import.meta.dir, '..'));
    needTools(SCRIPT, ['cmake', 'ninja', 'docker']);
    needVcpkg(SCRIPT);
    const cxx = await needCxx(run, SCRIPT);
    const steps = new Steps({ script: `${SCRIPT}${useSeat(SCRIPT)}`, root, run });
    using holds = new Holds({ script: SCRIPT, root, run, steps });
    await holds.build('debug');
    await configure(steps, root, 'debug', cxx);
    await build(steps, root, 'debug', ['lol_guard_probe']);
    const work = shares(options.commands, options.seed, jobs(process.env, availableParallelism()));
    await steps.step(
      'fuzz',
      dockerArgs({
        bun: realpathSync(process.execPath),
        script: join(root, 'scripts'),
        probe: join(buildDir(root, 'debug'), 'lol_guard_probe'),
        work,
      }),
      { cwd: root, heavy: true },
    );
    const tally = added(await Bun.file(steps.logFor('fuzz') ?? '').text(), work.length);
    if (tally === undefined) {
      await steps.summary('red', 'a worker did not finish: see the log');
      return EXIT.red;
    }
    for (const { seed, nth, command, gone } of tally.losses)
      process.stdout.write(`lost ${gone.join(', ')} (seed ${seed}, command ${nth}): ${command}\n`);
    const red = tally.lost > 0;
    await steps.summary(
      red ? 'red' : 'green',
      `${tally.ran} ran, ${tally.refused} refused (${tally.needless} without need), ${tally.lost} lost`,
    );
    return red ? EXIT.red : EXIT.ok;
  });
}
