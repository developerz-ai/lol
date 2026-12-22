// What a change asks the gate to check: the clang-tidy scope (and its CI shards) and the tests
// `bin/test --changed` runs. Pure: the callers read git and the tree.

import { createHash } from 'node:crypto';
import { includers, isTooling, moduleOf } from './includes';

/** A change here reaches every translation unit's checks or flags: tidy everything. */
const GLOBAL_TIDY_INPUTS =
  /(^|\/)\.clang-tidy$|^(CMakeLists\.txt|CMakePresets\.json|vcpkg\.json|vcpkg-configuration\.json|cmake\/|vcpkg-ports\/)/;

/** Prose and repo metadata: no test can see it. */
const INERT = /^(docs\/|\.claude\/|\.dz\/|\.github\/)|^[^/]*\.md$/;

export interface TidyInputs {
  /** tidyScopeKind's answer. */
  readonly scope: 'all' | 'changed';
  /** Changed (and new) files against the base; undefined when there is no base. */
  readonly changed: readonly string[] | undefined;
  readonly deleted: readonly string[];
  readonly sources: ReadonlyMap<string, string>;
}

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
 * The .cpp files clang-tidy checks: every one for 'all'; on a branch the changed .cpp files plus
 * every .cpp that includes a changed header (through other headers too); every one again when a
 * global input changed or was deleted, or when there is no base to diff against.
 */
export function tidyScope(i: TidyInputs): string[] {
  const all = [...i.sources.keys()].filter((f) => f.endsWith('.cpp')).sort();
  if (i.scope === 'all' || i.changed === undefined) return all;
  if ([...i.changed, ...i.deleted].some((f) => GLOBAL_TIDY_INPUTS.test(f))) return all;
  const cxx = i.changed.filter((f) => /^(src|tests|bench)\/.*\.[ch]pp$/.test(f));
  return includers(cxx, i.sources);
}

/** "k/n" → [k, n], or undefined unless 1 <= k <= n. */
export function parseShard(text: string): [number, number] | undefined {
  const match = /^(\d+)\/(\d+)$/.exec(text);
  if (match === null) return undefined;
  const k = Number(match[1]);
  const n = Number(match[2]);
  return k >= 1 && k <= n ? [k, n] : undefined;
}

/**
 * The k-th of n slices, by a hash of the path: every file is in exactly one, and stays in it when
 * others come and go. By position in the list, one new file moved nearly all of them to another
 * leg, whose clang-tidy cache had never seen them.
 */
export const shardOf = (files: readonly string[], k: number, n: number): string[] =>
  files.filter((f) => createHash('sha256').update(f).digest().readUInt32BE() % n === k - 1);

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
    (f) => moduleOf(f) === undefined && !INERT.test(f) && !isTooling(f) && !f.startsWith(E2E),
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
