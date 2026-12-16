// What a change asks the gate to check: the clang-tidy scope (and its CI shards) and the tests
// `bin/test --changed` runs. Pure: the callers read git and the tree.

import { includers, isTooling, moduleOf } from './includes';

/** A change here reaches every translation unit's checks or flags: tidy everything. */
const GLOBAL_TIDY_INPUTS =
  /(^|\/)\.clang-tidy$|^(CMakeLists\.txt|CMakePresets\.json|vcpkg\.json|vcpkg-configuration\.json|cmake\/|vcpkg-ports\/)/;

/** Prose and repo metadata: no test can see it. */
const INERT = /^(docs\/|\.claude\/|\.dz\/|\.github\/)|^[^/]*\.md$/;

export interface TidyInputs {
  /** 'all' on main (or LOL_TIDY=all); 'changed' on a branch. */
  readonly scope: 'all' | 'changed';
  /** Changed (and new) files against the base; undefined when there is no base. */
  readonly changed: readonly string[] | undefined;
  readonly deleted: readonly string[];
  readonly sources: ReadonlyMap<string, string>;
}

/**
 * The .cpp files clang-tidy checks: every one on main; on a branch the changed .cpp files plus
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

/** The k-th of n interleaved slices: every file is in exactly one shard. */
export const shardOf = <T>(items: readonly T[], k: number, n: number): T[] =>
  items.filter((_, i) => i % n === k - 1);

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
  const unowned = touched.find((f) => moduleOf(f) === undefined && !INERT.test(f) && !isTooling(f));
  if (unowned !== undefined) return { kind: 'all', because: `${unowned} belongs to no module` };
  const reached = [...touched, ...includers(changed, sources)];
  const labels = [...new Set(reached.flatMap((f) => moduleOf(f) ?? []))].sort();
  return labels.length === 0 ? { kind: 'none' } : { kind: 'labels', labels };
}
