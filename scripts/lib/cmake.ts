// The CMake and ninja plumbing every build script shares: which directory a run builds in and who
// has it, configure (from scratch when the compiler or toolchain file changed), build that keeps
// going past a failing file, and which files a preset builds.

import { createHash } from 'node:crypto';
import { existsSync, readdirSync, readFileSync, writeFileSync } from 'node:fs';
import { join, relative, resolve } from 'node:path';
import { setTimeout as sleep } from 'node:timers/promises';
import { refuse, ScriptExit, shutdown, usage } from './exit';
import { heavyWrap } from './heavy';
import { holderOf, type Lock, tryLock } from './lock';
import type { Steps } from './log';
import { type CompileEntry, real } from './tidy-cache';

type Env = Readonly<Record<string, string | undefined>>;

/** What LOL_SEAT may be: it becomes part of a directory name. */
const SEAT = /^[a-z0-9][a-z0-9-]{0,31}$/;

/**
 * LOL_SEAT=<name>: one of several agents in this checkout, with build and log directories of its
 * own (build/<preset>@<name>), so no two of them ever run ninja in one directory. Exports
 * LOL_BUILD_SUFFIX for every child: CMakePresets.json's binaryDir reads it, so the configure, build
 * and test presets all mean the seat's directory. Returns the suffix ('' without a seat); a name
 * that is not one is exit 64.
 */
export function useSeat(
  script: string,
  env: Record<string, string | undefined> = process.env,
): string {
  const seat = env['LOL_SEAT'] ?? '';
  if (seat !== '' && !SEAT.test(seat))
    throw usage(
      `${script}: bad LOL_SEAT=${seat} (want 1-32 of a-z 0-9 -, starting with a letter or digit)`,
    );
  const suffix = seat === '' ? '' : `@${seat}`;
  if (suffix === '') delete env['LOL_BUILD_SUFFIX'];
  else env['LOL_BUILD_SUFFIX'] = suffix;
  return suffix;
}

/** A preset's directory under build/, this run's seat included: debug, or debug@<seat>. */
export const buildName = (preset: string, env: Env = process.env): string =>
  `${preset}${env['LOL_BUILD_SUFFIX'] ?? ''}`;

/** Where a preset builds, as CMakePresets.json's binaryDir says. */
export const buildDir = (root: string, preset: string, env: Env = process.env): string =>
  join(root, 'build', buildName(preset, env));

/** The lock file of a build dir: held by the run that builds and tests in it. */
export const BUILD_LOCK = '.lol-lock';

/** How often a waiting run looks whether the build dir is free. */
const LOCK_POLL_MS = 500;

interface Holder {
  readonly pid: number;
  readonly script: string;
  /** It has no `heavy` slot yet, and needs one. */
  readonly queues: boolean;
}

/** What a build dir's lock file says of the run that has it. */
export const holderNote = (script: string, queues: boolean): string =>
  JSON.stringify({ pid: process.pid, script, queues } satisfies Holder);

/** The run a lock file names, or undefined between its lock and its note (the last one's is dead). */
function parseHolder(text: string): Holder | undefined {
  try {
    const holder = JSON.parse(text) as Holder;
    process.kill(holder.pid, 0);
    return holder;
  } catch {
    return undefined;
  }
}

export interface LockWait {
  readonly env?: Env;
  readonly pollMs?: number;
  readonly signal?: AbortSignal;
  /** Whether this box queues heavy work (heavy.ts); a test says. */
  readonly which?: (tool: string) => string | null;
}

/**
 * Takes a build dir for this run, from its configure to its last test: a second run in the same
 * directory would rebuild the binary the first one is testing. It waits its turn and says for
 * whom. The one case that is refused (75): this run already holds a `heavy` slot and the holder
 * still waits for one, so waiting could block the machine's queue for ever.
 */
export async function lockBuild(
  steps: Steps,
  root: string,
  preset: string,
  script: string,
  wait: LockWait = {},
): Promise<Lock> {
  const env = wait.env ?? process.env;
  const signal = wait.signal ?? shutdown.signal;
  const queues = heavyWrap(['x'], env, wait.which).length > 1;
  const note = holderNote(script, queues);
  const path = join(buildDir(root, preset, env), BUILD_LOCK);
  const name = `build/${buildName(preset, env)}`;
  let said = false;
  for (;;) {
    const lock = tryLock(path, note);
    if (lock !== undefined) return lock;
    const holder = parseHolder(holderOf(path));
    const who = holder === undefined ? 'another run' : `${holder.script} (pid ${holder.pid})`;
    if (holder?.queues === true && env['ULTIMATE_HEAVY_HOLD'] !== undefined)
      throw refuse(
        `${script}: ${name} is in use by ${who}, which still waits for a heavy slot, and this run already holds one: run it without \`heavy\` (it queues itself), or with LOL_SEAT=<name> for a build dir of its own`,
      );
    if (!said) steps.say(`waiting for ${who} to leave ${name}`);
    said = true;
    if (signal.aborted) throw new ScriptExit(130, '');
    await Bun.sleep(wait.pollMs ?? LOCK_POLL_MS);
  }
}

/** What a build dir's CMake cache has under `key`; undefined without either. */
export function cacheValue(dir: string, key: string): string | undefined {
  const path = join(dir, 'CMakeCache.txt');
  if (!existsSync(path)) return undefined;
  return new RegExp(`^${key}:[A-Z]*=(.*)$`, 'm').exec(readFileSync(path, 'utf8'))?.[1];
}

/** In a shared vcpkg tree, written by every build that reads the tree. bin/doctor --prune goes by
 * its age: a build in another clone is not to be seen from here. */
export const TREE_USED = '.lol-used';

/** Says that the build dir `dir` uses its shared vcpkg tree now. */
function useTree(dir: string): void {
  const tree = cacheValue(dir, 'LOL_SHARED_VCPKG_DIR') ?? '';
  if (tree !== '' && existsSync(tree)) writeFileSync(join(tree, TREE_USED), '');
}

/** Where a build dir records the dependency set it was configured with. */
export const DEPS_RECORD = 'lol-deps.sha256';

/**
 * The hash of what decides the vcpkg tree, as cmake/vcpkg_installed.cmake's key has it: vcpkg.json,
 * vcpkg-configuration.json, every overlay port file and lol's own triplets, each as `path NUL
 * content NUL`, in byte order.
 */
export function dependencySet(root: string): string {
  const below = (dir: string): string[] =>
    existsSync(join(root, dir))
      ? readdirSync(join(root, dir), { recursive: true, withFileTypes: true })
          .filter((e) => e.isFile())
          .map((e) => join(e.parentPath, e.name).slice(root.length + 1))
          .sort()
      : [];
  const files = [...below('vcpkg-ports'), ...below('ci/triplets')];
  const hash = createHash('sha256');
  for (const file of ['vcpkg.json', 'vcpkg-configuration.json', ...files]) {
    const path = join(root, file);
    if (!existsSync(path)) continue;
    hash.update(`${file}\0`).update(readFileSync(path)).update('\0');
  }
  return hash.digest('hex');
}

/**
 * The C++ compiler a build dir was configured with, when it was one of these scripts that did it
 * (the record is theirs): they probe a compiler first. undefined for a dir configured by hand.
 */
export function provenCxx(root: string, preset: string): string | undefined {
  const dir = buildDir(root, preset);
  return existsSync(join(dir, DEPS_RECORD)) ? cacheValue(dir, 'CMAKE_CXX_COMPILER') : undefined;
}

/**
 * Past these a step is stuck (a stalled download), not slow. A cold configure builds every
 * dependency (Boost, OpenSSL) through vcpkg: half an hour on a laptop, so the limit sits above it.
 * A cold sanitizer build had 444 of its 699 files after an hour on eight shared cores.
 */
export const CONFIGURE_LIMIT_MS = 45 * 60_000;
export const BUILD_LIMIT_MS = 120 * 60_000;

/** vcpkg's words for a download that failed at the server's end or on the way: worth another try,
 * unlike a wrong address or hash. */
const SERVER_FAILED =
  /curl operation failed with (response code (429|5\d\d)|error code (28|35|52|56|92))\b/;

/** vcpkg itself tries three times in as many seconds; what is built by then stays in its cache. */
const DOWNLOAD_WAITS_MS: readonly number[] = [30_000, 90_000];

/**
 * Configure a preset's build dir when it has no build files (or always), and from scratch (--fresh)
 * when CMake would otherwise keep something that no longer holds, silently or to fail much later:
 *   another compiler than `cxx` and `cc`, the pair the probe picked (bin/ci gcc-14 would grade with
 *   whatever came first);
 *   a toolchain file that vanished (a fleet box keeps build/ but gives each run a new vcpkg root), or
 *   a shared vcpkg tree that did (bin/doctor --prune takes an unused one);
 *   another dependency set, or none recorded: the package paths it found are the old tree's, and the
 *   build compiles against its headers (a missing `ic_set_paste_handler` after an isocline patch).
 */
export async function configure(
  steps: Steps,
  root: string,
  preset: string,
  compiler: { readonly cxx: string; readonly cc: string },
  always = false,
  downloadWaits = DOWNLOAD_WAITS_MS,
): Promise<void> {
  const { cxx, cc } = compiler;
  const dir = buildDir(root, preset);
  // Either half of the pair differing means another toolchain: CMake would keep the cached one.
  const differs = (lang: 'CXX' | 'C', want: string): boolean => {
    const have = cacheValue(dir, `CMAKE_${lang}_COMPILER`);
    // Invocation paths, not their targets: ccache symlinks g++-14 and clang++-19 to one binary
    // and picks the compiler by the name it was called with.
    return have !== undefined && have !== (Bun.which(want) ?? want);
  };
  const gone = ['CMAKE_TOOLCHAIN_FILE', 'LOL_SHARED_VCPKG_DIR'].some((key) => {
    const path = cacheValue(dir, key) ?? '';
    return path !== '' && !existsSync(path);
  });
  const deps = dependencySet(root);
  const record = join(dir, DEPS_RECORD);
  const recorded = existsSync(record) ? readFileSync(record, 'utf8').trim() : undefined;
  const built = existsSync(join(dir, 'build.ninja'));
  // A cache alone holds the stale package paths too.
  const depsChanged = (built || existsSync(join(dir, 'CMakeCache.txt'))) && recorded !== deps;
  const fresh = differs('CXX', cxx) || (cc !== '' && differs('C', cc)) || gone || depsChanged;
  if (!always && !fresh && built) return useTree(dir);
  const name = `${preset} configure`;
  for (const wait of [...downloadWaits, undefined]) {
    try {
      await steps.step(
        name,
        ['cmake', '--preset', preset, '--log-level=WARNING', ...(fresh ? ['--fresh'] : [])],
        // The probed pair, exported: with CXX unset CMake would pick the system default instead.
        {
          cwd: root,
          env: { CXX: cxx, CC: cc },
          heavy: true,
          limitMs: CONFIGURE_LIMIT_MS,
        },
      );
      break;
    } catch (e) {
      const log = steps.logFor(name) ?? '';
      if (wait === undefined || !existsSync(log)) throw e;
      if (!SERVER_FAILED.test(readFileSync(log, 'utf8'))) throw e;
      steps.say(`a server could not serve a download: again in ${wait / 1000}s`);
      await sleep(wait, undefined, { signal: shutdown.signal });
    }
  }
  writeFileSync(record, `${deps}\n`);
  useTree(dir);
}

/** Build, past a failing translation unit (ninja -k 0): one round reports every broken file. */
export async function build(
  steps: Steps,
  root: string,
  preset: string,
  targets: readonly string[] = [],
  { name = `${preset} build`, heavy = true }: { name?: string; heavy?: boolean } = {},
): Promise<void> {
  const target = targets.length === 0 ? [] : ['--target', ...targets];
  await steps.step(name, ['cmake', '--build', '--preset', preset, ...target, '--', '-k', '0'], {
    cwd: root,
    heavy,
    limitMs: BUILD_LIMIT_MS,
  });
}

/** A build dir's compile database, by repo-relative path; undefined when it has none. */
export function compileEntries(
  root: string,
  build: string,
): Map<string, CompileEntry[]> | undefined {
  const db = join(build, 'compile_commands.json');
  if (!existsSync(db)) return undefined;
  const top = real(root);
  const byFile = new Map<string, CompileEntry[]>();
  for (const entry of JSON.parse(readFileSync(db, 'utf8')) as CompileEntry[]) {
    const file = relative(top, real(resolve(entry.directory, entry.file)));
    byFile.set(file, [...(byFile.get(file) ?? []), entry]);
  }
  return byFile;
}

/** The repo-relative files a preset builds: those of its compile database. */
export const compiledFiles = (root: string, preset: string): Set<string> =>
  new Set(compileEntries(root, buildDir(root, preset))?.keys());

/** The environment a CMakePresets.json test preset sets (the sanitizer options), for a test run
 * that does not go through ctest. */
export function testPresetEnv(root: string, preset: string): Record<string, string> {
  const presets = JSON.parse(readFileSync(join(root, 'CMakePresets.json'), 'utf8')) as {
    testPresets?: { name: string; environment?: Record<string, string> }[];
  };
  return presets.testPresets?.find((p) => p.name === preset)?.environment ?? {};
}
