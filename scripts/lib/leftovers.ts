// What builds, tests and runs leave behind and nothing else cleans: bin/doctor lists it, and its
// --prune removes what only our own programs can have made.

import { existsSync, lstatSync, readdirSync, readFileSync, statSync } from 'node:fs';
import { join, relative } from 'node:path';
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

/** What a build dir's CMake cache has under `key`; undefined without either. */
export function cacheValue(dir: string, key: string): string | undefined {
  const path = join(dir, 'CMakeCache.txt');
  if (!existsSync(path)) return undefined;
  return new RegExp(`^${key}:[A-Z]*=(.*)$`, 'm').exec(readFileSync(path, 'utf8'))?.[1];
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

/** A shared vcpkg tree is kept this long after the last configure that used it. */
const KEEP_TREES_DAYS = 14;

/**
 * The shared vcpkg_installed trees, one per dependency set (cmake/vcpkg_installed.cmake). Each is
 * unpacked again from vcpkg's cache in seconds (cmake.ts's configure sees that one is gone), so one
 * goes that no build dir of `checkouts` names and nothing was configured with for two weeks: every
 * configure writes its manifest-info.json.
 */
export async function vcpkgTrees(
  r: Report,
  run: Runner,
  dir: string,
  checkouts: readonly string[],
  prune: boolean,
): Promise<void> {
  const trees = subdirs(dir);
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
      trees.flatMap((key) => {
        const used = join(dir, key, 'vcpkg/manifest-info.json');
        return existsSync(used) ? [[join(dir, key), age(used)] as const] : [];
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

/** What is under tmp/lol: the logs of a script nobody runs again (each run prunes its own
 * script's), and what somebody put there, which only they can call done. */
export async function scratchDir(
  r: Report,
  run: Runner,
  root: string,
  prune: boolean,
): Promise<void> {
  const dir = join(root, 'tmp/lol');
  const bases = subdirs(dir).map((name) => join(dir, name));
  const logs = new Map(bases.flatMap((base) => [...oldRuns(base)]));
  dispose(r, 'run log(s) older than a day', await measured(run, logs), prune);
  if (prune)
    for (const base of bases)
      if (readdirSync(base).join() === 'last' && !existsSync(join(base, 'last'))) removeTree(base);
  if (!existsSync(dir)) return;
  const there = readdirSync(dir).map((name) => join(dir, name));
  const idle = await measured(run, ages(await untouched(run, there, IDLE_DAYS)));
  const since = `untouched for ${IDLE_DAYS} days`;
  const big = (l: Leftover): boolean => l.kib >= BIG_KIB;
  for (const { kib, path } of idle.filter(big))
    fix(r, `${relative(root, path)} (${mib(kib)}), ${since}: rm -rf ${shq(relative(root, path))}`);
  const small = idle.filter((l) => !big(l));
  if (small.length > 0)
    note(r, `${small.length} more in tmp/lol (${total(small)}), ${since}: yours to delete`);
}
