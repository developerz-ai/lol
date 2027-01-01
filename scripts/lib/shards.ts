// The gate's unit tests as Catch2 shards: a few processes of lol_tests, each running a slice of
// its test cases, instead of one ctest process per TEST_CASE (thousands of them, each paying the
// sanitizer runtime's start). Opt in with LOL_TEST_SHARDS=<n>; ctest keeps one entry per test
// case, so `ctest -R <name>` selects exactly as before. The [slow] cases are sliced apart and start
// first: a long case that starts last ends the step alone. Everything that is not a lol_tests case
// (canaries, the binary's own checks) still runs through ctest; the end-to-end suite is a stage of
// its own.

import { E2E_CASES } from './ctest';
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
  readonly name?: string;
  readonly command?: readonly string[];
  readonly properties?: readonly { readonly name: string; readonly value: unknown }[];
}

export interface CtestSplit {
  /** The path of the unit binary, or undefined when ctest lists no case of it. */
  readonly binary: string | undefined;
  /** How many ctest entries the shards replace. */
  readonly unitCases: number;
  /** How many of those are labelled slow (Catch2's [slow]). */
  readonly slowCases: number;
  /** 1-based ctest numbers of everything else but the e2e suite, for `ctest -I 0,0,0,<n>,…`. */
  readonly others: number[];
}

/** Splits `ctest --show-only=json-v1` into the unit binary's cases and the rest; without `nightly`
 * the [nightly] cases are left out. */
export function splitCtest(json: string, nightly = false): CtestSplit {
  const tests = (JSON.parse(json) as { tests?: ShownTest[] }).tests ?? [];
  let binary: string | undefined;
  let unitCases = 0;
  let slowCases = 0;
  const others: number[] = [];
  const e2e = new RegExp(E2E_CASES);
  tests.forEach((t, i) => {
    const exe = t.command?.[0];
    if (exe !== undefined && exe.split('/').at(-1) === UNIT_BINARY) {
      binary = exe;
      const value = t.properties?.find((p) => p.name === 'LABELS')?.value;
      const labels: unknown[] = Array.isArray(value) ? value : [];
      if (!nightly && labels.includes('nightly')) return;
      unitCases += 1;
      if (labels.includes('slow')) slowCases += 1;
    } else if (!e2e.test(t.name ?? '')) {
      others.push(i + 1);
    }
  });
  return { binary, unitCases, slowCases, others };
}

/** One process: shard k (0-based) of the n slices of the cases `spec` selects. */
export interface Shard {
  readonly spec: string;
  readonly k: number;
  readonly n: number;
}

/** The shards of a binary with `cases` cases, `slow` of them [slow]: those first, n at most each.
 * `cases` counts what splitCtest does, so without `nightly` no [nightly] one. */
export function shardsOf(n: number, cases: number, slow: number, nightly = false): Shard[] {
  const but = nightly ? '' : '~[nightly]';
  const slices = (spec: string, count: number): Shard[] =>
    Array.from({ length: Math.min(n, count) }, (_, k) => ({ spec, k, n: Math.min(n, count) }));
  return [...slices(`[slow]${but}`, slow), ...slices(`~[slow]${but}`, cases - slow)];
}

/** A case (or a section of one) that takes longer is named in the report, of a green shard too. */
const LONG_CASE_S = 5;

/**
 * A shard's argv. The cases in a shuffled order, the same in every run: a shard is a slice of that
 * order, and in the order of the files the cases that remove worktrees made one shard of 232 s,
 * alone at the end of a run of 271 (GCC, run 51307700466). A case that is red only among others is
 * found again with the argv that ends its shard's report.
 */
export const shardArgv = (binary: string, { spec, k, n }: Shard): string[] => [
  binary,
  spec,
  '--order',
  'rand',
  '--rng-seed',
  '1',
  '--shard-count',
  String(n),
  '--shard-index',
  String(k),
  '--min-duration',
  String(LONG_CASE_S),
];

/** How many test cases a Catch2 run's summary says ran: "All tests passed (… in N test cases)" or
 * "test cases: N | …"; 0 when it says neither (a crash before the summary). The last one counts: a
 * process that a test forked, and a signal ended, prints one of its own before. */
export function casesRun(output: string): number {
  const match = [...output.matchAll(/in (\d+) test cases?\)|test cases:\s+(\d+)/g)].at(-1);
  return Number(match?.[1] ?? match?.[2] ?? 0);
}

/** Catch2's exit when every case it ran was skipped: ctest's SKIP_RETURN_CODE, not a failure. */
const ALL_SKIPPED = 4;

/**
 * A shard has no per-case timeout (ctest's is 120 s): a hung case would hold its shard until the
 * gate's step limit. Past this, the shard's process group is killed and the shard is red, its
 * output so far printed, the case it was in last. The slowest one takes 154 s (GCC's ASan on a cold
 * CI machine); a hung one is to be known soon, not after 20 minutes.
 */
export const SHARD_TIMEOUT_MS = 5 * 60_000;

export interface ShardsVerdict {
  /** 1-based numbers of the shards that failed or timed out. */
  readonly failed: number[];
  /** Test cases the shards ran, from Catch2's summaries. */
  readonly cases: number;
  /** One block per shard: its verdict line, then its whole output when red, else its summary. */
  readonly report: string;
}

/** Runs `shards` of `binary` in order, `slots` at a time, each bounded by `timeoutMs`. */
export async function runShards(
  run: Runner,
  binary: string,
  shards: readonly Shard[],
  timeoutMs = SHARD_TIMEOUT_MS,
  slots = shards.length,
): Promise<ShardsVerdict> {
  const n = shards.length;
  // A pool of `slots`: more, smaller shards than cores even out (one long shard no longer ends last
  // alone), and never more processes than cores at once.
  // A hung shard ends the run: it is red already, and said at once and not after the others.
  const results: (RunResult | undefined)[] = Array.from({ length: n }, () => undefined);
  let next = 0;
  let hung: number | undefined;
  const others = new AbortController();
  const worker = async (): Promise<void> => {
    for (
      let shard = shards[next];
      shard !== undefined && hung === undefined;
      shard = shards[next]
    ) {
      const at = next;
      next += 1;
      const result = await run(shardArgv(binary, shard), { timeoutMs, signal: others.signal });
      if (hung !== undefined && !result.timedOut) return; // stopped below
      results[at] = result;
      if (!result.timedOut) continue;
      hung ??= at + 1;
      others.abort();
    }
  };
  await Promise.all(Array.from({ length: Math.max(1, Math.min(slots, n)) }, worker));
  const failed: number[] = [];
  let report = '';
  results.forEach((r, k) => {
    if (r === undefined) {
      report += `--- shard ${k + 1}/${n}: stopped or not started, as shard ${hung} timed out\n`;
      return;
    }
    const ok = !r.timedOut && (r.code === 0 || r.code === ALL_SKIPPED);
    const how = r.timedOut ? `timed out after ${Math.round(timeoutMs / 1000)}s` : `exit ${r.code}`;
    const { spec = '' } = shards[k] ?? {};
    report += `--- shard ${k + 1}/${n} (${spec}): ${how} in ${Math.round(r.ms / 1000)}s\n`;
    if (ok) {
      const lines = r.stdout.trim().split('\n');
      const long = lines.filter((l) => /^\d+\.\d+ s: /.test(l));
      report += `${[...long, lines.at(-1) ?? ''].join('\n')}\n`;
    } else {
      failed.push(k + 1);
      const again = shards[k] === undefined ? '' : shardArgv(binary, shards[k]).join(' ');
      report += `${r.stdout}${r.stderr}\nagain: ${again}\n`;
    }
  });
  const cases = results.reduce((sum, r) => sum + casesRun(r?.stdout ?? ''), 0);
  return { failed, cases, report };
}

/** Why the shards' case count is short of the count ctest listed, or undefined when it is not. */
export function shortfall(ran: number, listed: number): string | undefined {
  return ran < listed
    ? `the shards ran ${ran} test cases, ctest lists ${listed}: ${listed - ran} never ran`
    : undefined;
}
