// What builds, tests and runs leave behind and nothing else cleans: bin/doctor lists it, and its
// --prune removes what only our own programs can have made.

import { existsSync, lstatSync, readdirSync, realpathSync, statSync } from 'node:fs';
import { join, relative } from 'node:path';
import { cacheValue, TREE_USED } from './cmake';
import type { Runner } from './exec';
import { oldRuns } from './log';
import {
  DAY_MS,
  dispose,
  fix,
  type Leftover,
  listed,
  measured,
  mib,
  note,
  ok,
  type Report,
  total,
} from './report';
import { removeTree } from './run-tmp';
import { shq } from './terminal';

/** The directories in `dir`, links to one too; none when it is not there. */
export function subdirs(dir: string): string[] {
  if (!existsSync(dir)) return [];
  return readdirSync(dir).filter(
    (name) => statSync(join(dir, name), { throwIfNoEntry: false })?.isDirectory() === true,
  );
}

/** The directories themselves in `dir`, no links, by a name that says whose they are: what
 * --prune may delete, or delete in. */
function ownDirs(dir: string, isOurs: (name: string) => boolean): string[] {
  if (!existsSync(dir)) return [];
  return readdirSync(dir, { withFileTypes: true })
    .filter((entry) => entry.isDirectory() && isOurs(entry.name))
    .map((entry) => join(dir, entry.name));
}

/** Those of `paths` nobody wrote anything in for `days`; one that cannot be read is not. */
async function untouched(run: Runner, paths: readonly string[], days: number): Promise<string[]> {
  const looked = await Promise.all(
    paths.map(async (path) => {
      const fresh = await run(['find', path, '-mtime', `-${days}`, '-print', '-quit']);
      return fresh.code === 0 && fresh.stdout === '' && fresh.stderr === '' ? [path] : [];
    }),
  );
  return looked.flat();
}

const age = (path: string): number => Date.now() - lstatSync(path).mtimeMs;

const ages = (paths: readonly string[]): Map<string, number> =>
  new Map(paths.map((path) => [path, age(path)]));

/** A shared vcpkg tree's name: the key cmake/vcpkg_installed.cmake makes. */
const TREE_KEY = /^[0-9a-f]{16}$/;

/** A shared vcpkg tree is kept this long after the last build that used it. */
const KEEP_TREES_DAYS = 14;

/**
 * The shared vcpkg_installed trees, one per dependency set (cmake/vcpkg_installed.cmake). Each is
 * unpacked again from vcpkg's cache in seconds (cmake.ts's configure sees that one is gone), so one
 * goes that no build dir of `checkouts` names and no build of any clone used for two weeks: each
 * writes TREE_USED, and every configure its manifest-info.json.
 */
export async function vcpkgTrees(
  r: Report,
  run: Runner,
  dir: string,
  checkouts: readonly string[],
  prune: boolean,
): Promise<void> {
  const trees = ownDirs(dir, (name) => TREE_KEY.test(name));
  if (trees.length === 0) return;
  const named = new Set(
    checkouts.flatMap((root) =>
      subdirs(join(root, 'build')).map((name) =>
        cacheValue(join(root, 'build', name), 'LOL_SHARED_VCPKG_DIR'),
      ),
    ),
  );
  const all = await measured(
    run,
    new Map(
      trees.flatMap((tree) => {
        const uses = [TREE_USED, 'vcpkg/manifest-info.json']
          .map((name) => join(tree, name))
          .filter((path) => existsSync(path));
        return uses.length > 0 ? [[tree, Math.min(...uses.map(age))] as const] : [];
      }),
    ),
  );
  ok(r, `shared vcpkg_installed trees: ${trees.length}, ${total(all)}, one per dependency set`);
  const stale = all.filter((t) => !named.has(t.path) && t.ageMs > KEEP_TREES_DAYS * DAY_MS);
  dispose(r, `of them unused for ${KEEP_TREES_DAYS} days`, stale, prune);
}

/** What a test makes in a temp dir (tests/support/temp_dir.hpp, tests/e2e, bench): mkdtemp's
 * letters behind one of these names. lol's own directories there have others. */
const TEST_DIR = /^lol-(test|bench|e2e(-[a-z]+)*)-[A-Za-z0-9]{6}$/;

/** The directories of a test program that was run by hand and killed (bin/test's own go with its
 * TMPDIR), a day without a change. Listed, never removed: a soak or a debugger may hold one. */
export async function testDirs(r: Report, run: Runner, temps: readonly string[]): Promise<void> {
  const uid = process.getuid?.();
  const mine = temps.flatMap((temp) =>
    subdirs(temp)
      .filter((name) => TEST_DIR.test(name))
      .map((name) => join(temp, name))
      .filter((path) => lstatSync(path).isDirectory() && lstatSync(path).uid === uid),
  );
  const old = await measured(run, ages(await untouched(run, mine, 1)));
  if (old.length > 0)
    note(r, `${old.length} directories of killed tests, yours to delete${listed(old)}`);
}

/** Something in tmp/lol of this size is worth a line of its own. */
const BIG_KIB = 100 * 1024;

/** Nobody works on what they have not touched for so long. */
const IDLE_DAYS = 2;

/** Where lol puts a file it would else have lost (docs/idea/07-storage.md): maybe the only copy. */
const KEPT = 'kept';

/** What is under tmp/lol: the logs of a script nobody runs again (each run prunes its own
 * script's), and what somebody put there, which only they can call done. */
export async function scratchDir(
  r: Report,
  run: Runner,
  root: string,
  prune: boolean,
): Promise<void> {
  const dir = join(root, 'tmp/lol');
  // A script's logs lie in a directory of its name, or its name@seat.
  const here = existsSync(dir) && realpathSync(dir) === join(realpathSync(root), 'tmp/lol');
  const isLogs = (name: string): boolean =>
    existsSync(join(root, 'bin', name.replace(/@[a-z0-9-]+$/, '')));
  const bases = here ? ownDirs(dir, isLogs) : [];
  const logs = new Map(bases.flatMap((base) => [...oldRuns(base)]));
  dispose(r, 'run log(s) older than a day', await measured(run, logs), prune);
  if (prune)
    for (const base of bases)
      if (readdirSync(base).join() === 'last' && !existsSync(join(base, 'last'))) removeTree(base);
  const there = existsSync(dir) ? readdirSync(dir).map((name) => join(dir, name)) : [];
  const all = await measured(run, ages(there));
  ok(r, `tmp/lol: ${total(all)}`);
  const unused = new Set(await untouched(run, there, IDLE_DAYS));
  const kept = all.find((l) => l.path === join(dir, KEPT));
  if (kept !== undefined)
    note(
      r,
      `tmp/lol/${KEPT} (${mib(kept.kib)}): files lol saved, maybe their only copy: look first`,
    );
  const idle = all.filter((l) => l !== kept && unused.has(l.path));
  const since = `untouched for ${IDLE_DAYS} days`;
  const big = (l: Leftover): boolean => l.kib >= BIG_KIB;
  for (const { kib, path } of idle.filter(big))
    fix(r, `${relative(root, path)} (${mib(kib)}), ${since}: rm -rf ${shq(relative(root, path))}`);
  const small = idle.filter((l) => !big(l));
  if (small.length > 0)
    note(r, `${small.length} small ones in tmp/lol (${total(small)}), ${since}: yours to delete`);
}
