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

/** True for the bin/ and scripts/ tooling: graded by the `scripts` stage, not a ctest label. */
export const isTooling = (path: string): boolean =>
  path.startsWith('bin/') ||
  path.startsWith('scripts/') ||
  ['package.json', 'bun.lock', 'tsconfig.json', 'biome.json', 'bunfig.toml'].includes(path);

const INCLUDE = /^[ \t]*#[ \t]*include[ \t]*"([^"]+)"/gm;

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
      const name = match[1] ?? '';
      const candidates = [
        posix.join(posix.dirname(file), name),
        posix.join('src', name),
        posix.join('tests', name),
      ];
      const hit = candidates.find((c) => sources.has(c) || want.has(c));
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
