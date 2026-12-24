// bun scripts/shard-run.ts <n> <binary> <cases> <slow> [--nightly]: runs a Catch2 binary as shards side by side
// (the gate, with LOL_TEST_SHARDS=<n>: scripts/lib/shards.ts says why). Each shard's output is printed whole
// once it ends, so the log reads shard by shard; the exit is 1 when any shard failed.

import { availableParallelism } from 'node:os';
import { flagBool, onlyFlags, parseArgs } from './lib/args';
import { run } from './lib/exec';
import { EXIT, main, red, usage } from './lib/exit';
import { runShards, shardCount, shardsOf, shortfall } from './lib/shards';
import { jobs } from './lib/toolchain';

export const HELP = `Usage: bun scripts/shard-run.ts <n> <catch2 binary> <cases> <slow cases> [--nightly]
Runs the binary's test cases as Catch2 shards, at most n for the [slow] cases, which start first,
and n for the rest; LOL_JOBS (else the cores) at a time, in the current directory and environment,
each shard killed after 5 min. Used by bin/check when LOL_TEST_SHARDS=<n> is set.
  <cases>       how many cases ctest lists for the binary: fewer run is red
  <slow cases>  how many of them are [slow]
  --nightly     run the [nightly] cases too (they are in both counts then)

Exit codes: 0 every shard passed (a shard whose cases all skipped counts) · 1 a shard failed, or
fewer cases ran than listed · 64 bad usage`;

if (import.meta.main) {
  await main(async () => {
    const args = parseArgs(process.argv.slice(2), ['nightly']);
    onlyFlags(args, ['nightly']);
    if (args.flags.has('help')) {
      process.stdout.write(`${HELP}\n`);
      return EXIT.ok;
    }
    const [countText, binary, casesText, slowText] = args.positional;
    const n = shardCount(countText);
    const cases = Number(casesText);
    const slow = Number(slowText);
    if (
      n === undefined ||
      Number.isNaN(n) ||
      binary === undefined ||
      args.positional.length !== 4 ||
      !Number.isInteger(cases) ||
      !Number.isInteger(slow) ||
      slow < 0 ||
      cases < slow
    )
      throw usage(
        `shard-run: want <n> <binary> <cases> <slow cases>, got ${args.positional.join(' ') || 'nothing'}`,
      );
    const shards = shardsOf(n, cases, slow, flagBool(args, 'nightly'));
    const started = performance.now();
    // As many at once as the box runs test processes (LOL_JOBS, else its cores).
    const verdict = await runShards(
      run,
      binary,
      shards,
      undefined,
      jobs(process.env, availableParallelism()),
    );
    process.stdout.write(verdict.report);
    const secs = Math.round((performance.now() - started) / 1000);
    if (verdict.failed.length > 0)
      throw red(
        `shard-run: shard(s) ${verdict.failed.join(' ')} of ${shards.length} failed (${secs}s)`,
      );
    const short = shortfall(verdict.cases, cases);
    if (short !== undefined) throw red(`shard-run: ${short} (${secs}s)`);
    process.stdout.write(
      `shard-run: ${verdict.cases} test cases passed in ${shards.length} shards, ${secs}s\n`,
    );
    return EXIT.ok;
  });
}
