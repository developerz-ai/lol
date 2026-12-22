// bin/soak: the long soak, run by hand. The e2e soak test with many more steps: a run of days on a
// clock 2000 times faster, through outages, cut replies, a usage limit, compactions and a kill -9.
// Then the scale test at full size. CI runs the same two smaller (90 steps, 20k lines a PR); these
// have no ctest timeout.

import { join } from 'node:path';
import { flagString, onlyFlags, parseArgs } from './lib/args';
import { build, buildDir, configure, useSeat } from './lib/cmake';
import { run } from './lib/exec';
import { EXIT, main, usage } from './lib/exit';
import { Holds } from './lib/holds';
import { Steps } from './lib/log';
import { needCxx, needTools, needVcpkg } from './lib/toolchain';

export const HELP = `Usage: bin/soak [--steps N] [--preset debug|release]
  --steps N    steps of the run, 300 to 1000000 (default 3000; CI runs 90)
  --preset p   the build to soak (default debug; release for RSS figures closer to a user's)

Builds the preset, then runs two e2e tests:
  [soak]    LOL_SOAK_STEPS=N: every step ran once, nothing was forgotten across compactions, and
            RSS, open fds and lol.db stop growing
  [scale]   LOL_SCALE_LINES=100000: three PRs of 100k changed lines each reach met (CI: 20k)
Output: one summary line plus the tests' own figures (steps, compactions, outages, RSS and fds
early → late, lol.db size; PRs, lines); full log in tmp/lol/soak/last/. LOL_SEAT=<name> builds in
build/<preset>@<name>, as in bin/test.

Exit codes: 0 pass · 64 bad usage · 75 a tool, vcpkg or a C++23 compiler is missing · 1 red`;

const SCRIPT = 'bin/soak';
const PRESETS = ['debug', 'release'];
// The gate's 90 steps show that every fault is survived; whether memory stays flat takes longer.
const MIN_STEPS = 300;
const MAX_STEPS = 1_000_000;
const SCALE_LINES = '100000';

/** The validated options, or undefined for help; throws exit 64 on a bad value. */
export function soakOptions(
  argv: readonly string[],
): { steps: number; preset: string } | undefined {
  const args = parseArgs(argv);
  if (args.flags.has('help')) return undefined;
  onlyFlags(args, ['steps', 'preset']);
  if (args.positional.length > 0) throw usage(`unexpected argument ${args.positional[0]}`);
  const stepsText = flagString(args, 'steps') ?? '3000';
  const steps = Number(stepsText);
  if (!/^\d+$/.test(stepsText) || steps < MIN_STEPS || steps > MAX_STEPS) {
    throw usage(`--steps needs a whole number from ${MIN_STEPS} to ${MAX_STEPS}`);
  }
  const preset = flagString(args, 'preset') ?? 'debug';
  if (!PRESETS.includes(preset)) throw usage(`--preset is one of ${PRESETS.join(', ')}`);
  return { steps, preset };
}

/** The tests' lines of figures (their WARNs, one each); undefined when there is none. */
export function figures(log: string): string | undefined {
  const lines = [...log.matchAll(/^\s*((?:soak|scale): .+)$/gm)].map((m) => m[1]);
  return lines.length > 0 ? lines.join(' · ') : undefined;
}

if (import.meta.main) {
  await main(async () => {
    const options = soakOptions(process.argv.slice(2));
    if (options === undefined) {
      process.stdout.write(`${HELP}\n`);
      return EXIT.ok;
    }
    const { steps, preset } = options;
    const root = join(import.meta.dir, '..');
    needTools(SCRIPT, ['cmake', 'ninja']);
    needVcpkg(SCRIPT);
    const cxx = await needCxx(run, SCRIPT);
    const out = new Steps({ script: `${SCRIPT}${useSeat(SCRIPT)}`, root, run });
    using holds = new Holds({ script: SCRIPT, root, run, steps: out });
    await holds.build(preset);
    await configure(out, root, preset, cxx);
    await build(out, root, preset, ['lol_e2e_tests']);
    const binary = join(buildDir(root, preset), 'tests', 'e2e', 'lol_e2e_tests');
    await out.step('soak', [binary, '[soak],[scale]'], {
      cwd: root,
      env: {
        ...(await holds.testEnv()),
        LOL_SOAK_STEPS: String(steps),
        LOL_SCALE_LINES: SCALE_LINES,
      },
      heavy: true,
    });
    const log = await Bun.file(out.logFor('soak') ?? '').text();
    await out.summary('green', figures(log) ?? `${steps} steps`);
    return EXIT.ok;
  });
}
