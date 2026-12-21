// The gate's unit tests as Catch2 shards: a few processes of lol_tests, each running a slice of
// its test cases, instead of one ctest process per TEST_CASE (1,600 of them, each paying the
// sanitizer runtime's start). Opt in with LOL_TEST_SHARDS=<n>; ctest keeps one entry per test
// case, so `ctest -R <name>` selects exactly as before. Everything that is not a lol_tests case
// (e2e, canaries, the binary's own checks) still runs through ctest.

import type { Runner, RunResult } from './exec';

/** The binary the shards run: every tests/*_test.cpp in one Catch2 program (CMakeLists.txt). */
export const UNIT_BINARY = 'lol_tests';

/** LOL_TEST_SHARDS: undefined (off) or a shard count >= 1. */
export function shardCount(text: string | undefined): number | undefined {
  if (text === undefined || text === '' || text === '0') return undefined;
  if (!/^[1-9]\d*$/.test(text)) return Number.NaN;
  return Number(text);
}

interface ShownTest {
  readonly command?: readonly string[];
}

export interface CtestSplit {
  /** The path of the unit binary, or undefined when ctest lists no case of it. */
  readonly binary: string | undefined;
  /** How many ctest entries the shards replace. */
  readonly unitCases: number;
  /** 1-based ctest numbers of everything else, for `ctest -I 0,0,0,<n>,…`. */
  readonly others: number[];
}

/** Splits `ctest --show-only=json-v1` into the unit binary's cases and the rest. */
export function splitCtest(json: string): CtestSplit {
  const tests = (JSON.parse(json) as { tests?: ShownTest[] }).tests ?? [];
  let binary: string | undefined;
  let unitCases = 0;
  const others: number[] = [];
  tests.forEach((t, i) => {
    const exe = t.command?.[0];
    if (exe !== undefined && exe.split('/').at(-1) === UNIT_BINARY) {
      binary = exe;
      unitCases += 1;
    } else {
      others.push(i + 1);
    }
  });
  return { binary, unitCases, others };
}

/** The argv of shard k (0-based) of n: the same cases ctest runs, in declaration order. */
export const shardArgv = (binary: string, k: number, n: number): string[] => [
  binary,
  '--order',
  'decl',
  '--shard-count',
  String(n),
  '--shard-index',
  String(k),
];

/** How many test cases a Catch2 run's summary says ran: "All tests passed (… in N test cases)" or
 * "test cases: N | …"; 0 when it says neither (a crash before the summary). */
export function casesRun(output: string): number {
  const match = /in (\d+) test cases?\)|test cases:\s+(\d+)/.exec(output);
  return Number(match?.[1] ?? match?.[2] ?? 0);
}

/** Catch2's exit when every case it ran was skipped: ctest's SKIP_RETURN_CODE, not a failure. */
const ALL_SKIPPED = 4;

/**
 * A shard has no per-case timeout (ctest's is 120 s): a hung case would hold its shard until the
 * gate's step limit. Past this, the shard's process group is killed and the shard is red, its
 * output so far printed, the case it was in last.
 */
export const SHARD_TIMEOUT_MS = 20 * 60_000;

export interface ShardsVerdict {
  /** 1-based numbers of the shards that failed or timed out. */
  readonly failed: number[];
  /** Test cases the shards ran, from Catch2's summaries. */
  readonly cases: number;
  /** One block per shard: its verdict line, then its whole output when red, else its summary. */
  readonly report: string;
}

/** Runs the n shards of `binary`, `slots` at a time, each bounded by `timeoutMs`. */
export async function runShards(
  run: Runner,
  binary: string,
  n: number,
  timeoutMs = SHARD_TIMEOUT_MS,
  slots = n,
): Promise<ShardsVerdict> {
  // A pool of `slots`: more, smaller shards than cores even out (one long shard no longer ends last
  // alone), and never more processes than cores at once.
  const results: RunResult[] = new Array(n);
  let next = 0;
  const worker = async (): Promise<void> => {
    while (next < n) {
      const k = next;
      next += 1;
      results[k] = await run(shardArgv(binary, k, n), { timeoutMs });
    }
  };
  await Promise.all(Array.from({ length: Math.max(1, Math.min(slots, n)) }, worker));
  const failed: number[] = [];
  let report = '';
  results.forEach((r, k) => {
    const ok = !r.timedOut && (r.code === 0 || r.code === ALL_SKIPPED);
    const how = r.timedOut ? `timed out after ${Math.round(timeoutMs / 1000)}s` : `exit ${r.code}`;
    report += `--- shard ${k + 1}/${n}: ${how} in ${Math.round(r.ms / 1000)}s\n`;
    if (ok) {
      report += `${r.stdout.trim().split('\n').at(-1) ?? ''}\n`;
    } else {
      failed.push(k + 1);
      report += `${r.stdout}${r.stderr}\n`;
    }
  });
  const cases = results.reduce((sum, r) => sum + casesRun(r.stdout), 0);
  return { failed, cases, report };
}

/** Why the shards' case count is short of the count ctest listed, or undefined when it is not. */
export function shortfall(ran: number, listed: number): string | undefined {
  return ran < listed
    ? `the shards ran ${ran} test cases, ctest lists ${listed}: ${listed - ran} never ran`
    : undefined;
}
