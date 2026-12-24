// Which modules and translation units a change reaches, from the source alone (no build): the
// tidy scope, `bin/check <paths>` and `bin/test --changed` all ask this.

import { posix } from 'node:path';

/**
 * The module (= Catch2 tag = ctest label) a path belongs to, or undefined.
 *   src/lol/<m>/... · src/lol/<m>.cpp|hpp · tests/<m>[_x]_test.cpp · tests/support/<m>_fakes.hpp
 */
export function moduleOf(path: string): string | undefined {
  const patterns = [
    /^src\/lol\/([a-z0-9_]+)(\/.*|\.[ch]pp)$/,
    /^tests\/([a-z0-9]+)(_[a-z0-9_]*)?_test\.cpp$/,
    /^tests\/support\/([a-z0-9]+)_fakes\.hpp$/,
  ];
  for (const re of patterns) {
    const match = re.exec(path);
    if (match !== null) return match[1];
  }
  return undefined;
}

/** True for the bin/, scripts/ and CI tooling: graded by the `scripts` stage, not a ctest label. */
export const isTooling = (path: string): boolean =>
  /^(bin|scripts|ci|\.github)\//.test(path) ||
  ['action.yml', 'package.json', 'bun.lock', 'tsconfig.json', 'biome.json', 'bunfig.toml'].includes(
    path,
  );

/** One quoted `#include "…"` per match, its name in group 1: lol's own includes are quoted. */
export const INCLUDE = /^[ \t]*#[ \t]*include[ \t]*"([^"]+)"/gm;

/**
 * The repo path a quoted include in `file` names: next to the file, then under src/, then under
 * tests/ (the compiler's order for lol's headers), the first `known` one; undefined for a header
 * no source provides (a generated one: lol/version.hpp, lol/embedded.hpp).
 */
export function resolveInclude(
  file: string,
  name: string,
  known: (path: string) => boolean,
): string | undefined {
  return [
    posix.join(posix.dirname(file), name),
    posix.join('src', name),
    posix.join('tests', name),
  ].find(known);
}

/**
 * Every .cpp under src/, tests/ and bench/ that includes one of `targets`, directly or through other
 * headers of ours (a .cpp in `targets` counts too). lol's own includes are quoted and resolve next
 * to the including file, then under src/, then under tests/: that is the whole graph.
 *
 * `sources` maps each repo-relative src/, tests/ or bench/ path to its text.
 */
export function includers(
  targets: readonly string[],
  sources: ReadonlyMap<string, string>,
): string[] {
  const want = new Set(targets.map((t) => posix.normalize(t)));
  const usedBy = new Map<string, string[]>();
  for (const [file, text] of sources) {
    for (const match of text.matchAll(INCLUDE)) {
      const hit = resolveInclude(file, match[1] ?? '', (c) => sources.has(c) || want.has(c));
      if (hit === undefined) continue;
      usedBy.set(hit, [...(usedBy.get(hit) ?? []), file]);
    }
  }
  const seen = new Set(want);
  const queue = [...want];
  for (let next = queue.shift(); next !== undefined; next = queue.shift()) {
    for (const user of usedBy.get(next) ?? []) {
      if (!seen.has(user)) {
        seen.add(user);
        queue.push(user);
      }
    }
  }
  return [...seen].filter((f) => f.endsWith('.cpp')).sort();
}
