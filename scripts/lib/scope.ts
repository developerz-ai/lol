// What a change asks the gate to check: the clang-tidy scope (and its CI shards) and the tests
// `bin/test --changed` runs. Pure: the callers read git and the tree.

import { includers, isTooling, moduleOf } from './includes';

/** Not a script, for all that it is in ci/: how vcpkg builds the packages every build links. */
export const TRIPLETS = /^ci\/triplets\//;

/** A change here reaches every translation unit's checks or flags: tidy everything. */
const GLOBAL_TIDY_INPUTS =
  /(^|\/)\.clang-tidy$|^(CMakeLists\.txt|CMakePresets\.json|vcpkg\.json|vcpkg-configuration\.json|cmake\/|vcpkg-ports\/|ci\/triplets\/)/;

/** Prose, repo metadata, and web/, whose tests are its own: no C++ test can see it. */
const INERT = /^(docs\/|web\/|\.claude\/|\.dz\/|\.github\/)|^[^/]*\.md$/;

export interface TidyInputs {
  /** tidyScopeKind's answer. */
  readonly scope: 'all' | 'changed';
  /** Changed (and new) files against the base; undefined when there is no base. */
  readonly changed: readonly string[] | undefined;
  readonly deleted: readonly string[];
  readonly sources: ReadonlyMap<string, string>;
}

/** CI's nightly or a run by hand (`gh workflow run ci.yml`): the [nightly] test cases run too. */
export const isNightly = (env: Readonly<Record<string, string | undefined>>): boolean =>
  ['schedule', 'workflow_dispatch'].includes(env['GITHUB_EVENT_NAME'] ?? '');

/**
 * How much clang-tidy checks: LOL_TIDY=all|changed wins; CI's nightly (schedule) run checks
 * everything; a push to main checks what its merge changed against HEAD^1, which saves the merge's
 * verdict most of the tidy time (the nightly catches what a header's new check finds elsewhere);
 * main outside CI checks everything; a branch checks its change.
 */
export function tidyScopeKind(
  env: Readonly<Record<string, string | undefined>>,
  ref: string,
): 'all' | 'changed' {
  const forced = env['LOL_TIDY'];
  if (forced === 'all' || forced === 'changed') return forced;
  if (env['GITHUB_EVENT_NAME'] === 'schedule') return 'all';
  if (ref !== 'refs/heads/main') return 'changed';
  return env['GITHUB_EVENT_NAME'] === 'push' ? 'changed' : 'all';
}

/**
 * The .cpp files a change puts in question: every one for 'all'; on a branch the changed .cpp files
 * plus every .cpp that includes a changed header (through other headers too); every one again when a
 * global input changed or was deleted, or when there is no base to diff against. The caller drops
 * those clang-tidy does not check (isLinted).
 */
export function tidyScope(i: TidyInputs): string[] {
  const all = [...i.sources.keys()].filter((f) => f.endsWith('.cpp')).sort();
  if (i.scope === 'all' || i.changed === undefined) return all;
  if ([...i.changed, ...i.deleted].some((f) => GLOBAL_TIDY_INPUTS.test(f))) return all;
  const cxx = i.changed.filter((f) => /^(src|tests|bench)\/.*\.[ch]pp$/.test(f));
  return includers(cxx, i.sources);
}

/** A source clang-tidy checks: not boost_impl.cpp, which only compiles Boost's own implementation. */
export const isLinted = (file: string): boolean =>
  file.endsWith('.cpp') && file !== 'src/boost_impl.cpp';

/** "k/n" → [k, n], or undefined unless 1 <= k <= n. */
export function parseShard(text: string): [number, number] | undefined {
  const match = /^(\d+)\/(\d+)$/.exec(text);
  if (match === null) return undefined;
  const k = Number(match[1]);
  const n = Number(match[2]);
  return k >= 1 && k <= n ? [k, n] : undefined;
}

/**
 * What clang-tidy takes for a file, in no unit: measured, about a fixed part for the headers and the
 * rest by size, four times as much for lol's own code, which the path analyzer walks, as for its
 * tests, which it does not (tests/.clang-tidy).
 */
export const tidyWeight = (file: string, bytes: number): number =>
  20_000 + bytes * (file.startsWith('tests/') ? 1 : 4);

/**
 * The k-th of n slices of about one weight: the heaviest file first, each to the slice that has the
 * least so far. Every CI leg works out all slices from the same tree, so each file is in exactly
 * one; nothing that differs between two legs (a cache, a clock) may go into it. A file may be
 * another leg's in the next run: each leg restores the clean results of all of them (ci.yml).
 */
export function shardOf(weights: ReadonlyMap<string, number>, k: number, n: number): string[] {
  const load = Array.from({ length: n }, () => 0);
  const mine: string[] = [];
  const heaviest = [...weights].sort(([a, x], [b, y]) => y - x || (a < b ? -1 : 1));
  for (const [file, weight] of heaviest) {
    const least = load.indexOf(Math.min(...load));
    load[least] = (load[least] ?? 0) + weight;
    if (least === k - 1) mine.push(file);
  }
  return mine.sort();
}

export type TestScope =
  | { readonly kind: 'none' }
  | { readonly kind: 'all'; readonly because: string }
  | { readonly kind: 'labels'; readonly labels: readonly string[] };

/**
 * The tests a change needs: the touched modules and every module whose sources include a touched
 * header; all of them when a changed file belongs to no module and is not prose (src/main.cpp,
 * CMake, prompts/, skills/, fixtures); none for prose or tooling only (bin/, scripts/ have their
 * own stage).
 */
export function testScope(
  changed: readonly string[],
  sources: ReadonlyMap<string, string>,
  deleted: readonly string[] = [],
): TestScope {
  // A deleted file still names its module (its tests must still pass); it includes nothing.
  const touched = [...changed, ...deleted];
  const unowned = touched.find(
    (f) =>
      TRIPLETS.test(f) ||
      (moduleOf(f) === undefined && !INERT.test(f) && !isTooling(f) && !f.startsWith(E2E)),
  );
  if (unowned !== undefined) return { kind: 'all', because: `${unowned} belongs to no module` };
  const reached = [...touched, ...includers(changed, sources)];
  const labels = [...new Set(reached.flatMap((f) => moduleOf(f) ?? []))].sort();
  return labels.length === 0 ? { kind: 'none' } : { kind: 'labels', labels };
}

/**
 * The fast tests (bin/test's default, a prompts/ change's scoped gate): every test but the slow,
 * the end-to-end and the fuzz-corpus ones (their binaries are not built for it; the full gate's
 * asan stage runs them all).
 */
export const FAST = ['-LE', 'slow|e2e|fuzz'] as const;

/** The end-to-end suite: its own binary (lol_e2e_tests), graded by e2eScope, not by a label. */
const E2E = 'tests/e2e/';

/**
 * The end-to-end cases a change needs: each changed tests/e2e/*_test.cpp file's own cases; every
 * case when the harness, fixtures, fake server or CMake of the suite changed or was deleted
 * ('all'): a surviving case may need what went. A deleted test file has no case left to run.
 */
export function e2eScope(
  changed: readonly string[],
  deleted: readonly string[] = [],
): readonly string[] | 'all' {
  const isCase = (f: string): boolean => /^tests\/e2e\/[^/]+_test\.cpp$/.test(f);
  if (deleted.some((f) => f.startsWith(E2E) && !isCase(f))) return 'all';
  const mine = changed.filter((f) => f.startsWith(E2E));
  const files = mine.filter(isCase);
  return files.length < mine.length ? 'all' : files;
}

/**
 * The targets a run's ctest arguments need built, so nothing ungraded is built:
 *   module labels only (--changed) → lol_tests, which holds every labelled case;
 *   the fast tests → also lol (version_flag, unknown_flag_fails), not the binaries of the cases
 *     the selection leaves out (the e2e suite, the kernel bench's summary);
 *   ctest arguments of the caller's → everything (undefined): any test may be picked.
 */
export function targetsFor(ctestArgs: readonly string[], userArgs: boolean): string[] | undefined {
  if (userArgs) return undefined;
  if (ctestArgs.includes('-L')) return ['lol_tests'];
  return ['lol_tests', 'lol'];
}

/** The executables whose own translation unit lol_tests never compiles. */
const ENTRY_POINTS: Readonly<Record<string, string>> = {
  'src/main.cpp': 'lol',
  'bench/kernels.cpp': 'lol_bench_kernels',
};

/**
 * What a scoped gate builds: `targets`, plus each executable whose entry point the change
 * reaches (`reached`: the touched files and their includers), so a broken `main` links red.
 */
export function withEntryPoints(targets: readonly string[], reached: readonly string[]): string[] {
  const entries = reached.flatMap((f) => ENTRY_POINTS[f] ?? []);
  return [...new Set([...targets, ...entries])];
}
