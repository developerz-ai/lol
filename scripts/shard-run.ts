// bun scripts/shard-run.ts <n> <binary>: runs a Catch2 binary as n shards side by side (the gate,
// with LOL_TEST_SHARDS=<n>: scripts/lib/shards.ts says why). Each shard's output is printed whole
// once it ends, so the log reads shard by shard; the exit is 1 when any shard failed.

import { onlyFlags, parseArgs } from './lib/args';
import { run } from './lib/exec';
import { EXIT, main, red, usage } from './lib/exit';
import { runShards, shardCount } from './lib/shards';

export const HELP = `Usage: bun scripts/shard-run.ts <n> <catch2 binary>
Runs the binary's test cases as n Catch2 shards in parallel, in the current directory and
environment, each shard killed after 20 min. Used by bin/check when LOL_TEST_SHARDS=<n> is set.

Exit codes: 0 every shard passed (a shard whose cases all skipped counts) · 1 a shard failed ·
64 bad usage`;

if (import.meta.main) {
  await main(async () => {
    const args = parseArgs(process.argv.slice(2));
    onlyFlags(args, []);
    if (args.flags.has('help')) {
      process.stdout.write(`${HELP}\n`);
      return EXIT.ok;
    }
    const [countText, binary] = args.positional;
    const n = shardCount(countText);
    if (n === undefined || Number.isNaN(n) || binary === undefined || args.positional.length !== 2)
      throw usage(`shard-run: want <n> <binary>, got ${args.positional.join(' ') || 'nothing'}`);
    const started = performance.now();
    const verdict = await runShards(run, binary, n);
    process.stdout.write(verdict.report);
    const secs = Math.round((performance.now() - started) / 1000);
    if (verdict.failed.length > 0)
      throw red(`shard-run: shard(s) ${verdict.failed.join(' ')} of ${n} failed (${secs}s)`);
    process.stdout.write(
      `shard-run: ${verdict.cases} test cases passed in ${n} shards, ${secs}s\n`,
    );
    return EXIT.ok;
  });
}
