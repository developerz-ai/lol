// The CMake and ninja plumbing every build script shares: which directory a run builds in and who
// has it, configure (from scratch when the compiler or toolchain file changed), build that keeps
// going past a failing file, and which files a preset builds.

import { createHash } from 'node:crypto';
import { existsSync, readdirSync, readFileSync, realpathSync, writeFileSync } from 'node:fs';
import { join, relative, resolve } from 'node:path';
import { refuse, ScriptExit, shutdown, usage } from './exit';
import { heavyWrap } from './heavy';
import { holderOf, type Lock, tryLock } from './lock';
import type { Steps } from './log';
import type { CompileEntry } from './tidy-cache';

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
    if (!said) steps.say(`waiting for ${who} to leave ${name} (LOL_SEAT=<name> builds apart)`);
    said = true;
    if (signal.aborted) throw new ScriptExit(130, '');
    await Bun.sleep(wait.pollMs ?? LOCK_POLL_MS);
  }
}

/** The C++ (or C) compiler a build dir was configured with, or undefined. */
export function cachedCompiler(
  root: string,
  preset: string,
  lang: 'CXX' | 'C' = 'CXX',
): string | undefined {
  const cache = join(buildDir(root, preset), 'CMakeCache.txt');
  if (!existsSync(cache)) return undefined;
  return new RegExp(`^CMAKE_${lang}_COMPILER:[A-Z]*=(.+)$`, 'm').exec(
    readFileSync(cache, 'utf8'),
  )?.[1];
}

/** The vcpkg toolchain file a build dir was configured with, or undefined. */
export function cachedToolchain(root: string, preset: string): string | undefined {
  const cache = join(buildDir(root, preset), 'CMakeCache.txt');
  if (!existsSync(cache)) return undefined;
  return /^CMAKE_TOOLCHAIN_FILE:[A-Z]*=(.*)$/m.exec(readFileSync(cache, 'utf8'))?.[1];
}

/** Where a build dir records the dependency set it was configured with. */
export const DEPS_RECORD = 'lol-deps.sha256';

/**
 * The hash of what decides the vcpkg tree: vcpkg.json, vcpkg-configuration.json and every overlay
 * port file, each as `path NUL content NUL`, in byte order. bin/lib.sh's deps_hash computes the
 * same, so either script reads what the other wrote.
 */
export function dependencySet(root: string): string {
  const ports = join(root, 'vcpkg-ports');
  const portFiles = existsSync(ports)
    ? readdirSync(ports, { recursive: true, withFileTypes: true })
        .filter((e) => e.isFile())
        .map((e) => join(e.parentPath, e.name).slice(root.length + 1))
        .sort()
    : [];
  const hash = createHash('sha256');
  for (const file of ['vcpkg.json', 'vcpkg-configuration.json', ...portFiles]) {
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
export const provenCxx = (root: string, preset: string): string | undefined =>
  existsSync(join(buildDir(root, preset), DEPS_RECORD)) ? cachedCompiler(root, preset) : undefined;

/** `path` without links; as it is when it is not there. */
export const real = (path: string): string => {
  try {
    return realpathSync(path);
  } catch {
    return path;
  }
};

/**
 * Past these a step is stuck (a stalled download), not slow. A cold configure builds every
 * dependency (Boost, OpenSSL) through vcpkg: half an hour on a laptop, so the limit sits above it.
 */
export const CONFIGURE_LIMIT_MS = 45 * 60_000;
export const BUILD_LIMIT_MS = 60 * 60_000;

/**
 * Configure a preset's build dir when it has no build files (or always), and from scratch (--fresh)
 * when it was configured with another compiler than `cxx`, or when its cached toolchain file has
 * vanished: CMake would otherwise keep the old compiler silently (bin/ci gcc-14 grading with
 * whatever came first), or re-include a toolchain file from another box's deleted temp HOME and
 * fail at configure. Fleet boxes keep build/ but give each run a fresh vcpkg root. CC and CXX are
 * the pair the probe picked. Also from scratch when the dependency set changed since (or was never
 * recorded): CMake keeps the package paths it found in the old vcpkg tree, and the build then
 * compiles against stale headers (a missing `ic_set_paste_handler` after an isocline patch).
 */
export async function configure(
  steps: Steps,
  root: string,
  preset: string,
  compiler: { readonly cxx: string; readonly cc: string },
  always = false,
): Promise<void> {
  const { cxx, cc } = compiler;
  // Either half of the pair differing means another toolchain: CMake would keep the cached one.
  const differs = (lang: 'CXX' | 'C', want: string): boolean => {
    const have = cachedCompiler(root, preset, lang);
    // Invocation paths, not their targets: ccache symlinks g++-14 and clang++-19 to one binary
    // and picks the compiler by the name it was called with.
    return have !== undefined && have !== (Bun.which(want) ?? want);
  };
  const toolchain = cachedToolchain(root, preset);
  const toolchainGone = toolchain !== undefined && toolchain !== '' && !existsSync(toolchain);
  const dir = buildDir(root, preset);
  const deps = dependencySet(root);
  const record = join(dir, DEPS_RECORD);
  const recorded = existsSync(record) ? readFileSync(record, 'utf8').trim() : undefined;
  const built = existsSync(join(dir, 'build.ninja'));
  // A cache alone holds the stale package paths too.
  const depsChanged = (built || existsSync(join(dir, 'CMakeCache.txt'))) && recorded !== deps;
  const fresh =
    differs('CXX', cxx) || (cc !== '' && differs('C', cc)) || toolchainGone || depsChanged;
  if (!always && !fresh && built) return;
  await steps.step(
    `${preset} configure`,
    ['cmake', '--preset', preset, '--log-level=WARNING', ...(fresh ? ['--fresh'] : [])],
    // The probed pair, exported: with CXX unset CMake would pick the system default instead.
    {
      cwd: root,
      env: { CXX: cxx, CC: cc },
      heavy: true,
      limitMs: CONFIGURE_LIMIT_MS,
    },
  );
  writeFileSync(record, `${deps}\n`);
}

/** Build, past a failing translation unit (ninja -k 0): one round reports every broken file. */
export async function build(
  steps: Steps,
  root: string,
  preset: string,
  targets: readonly string[] = [],
  name = `${preset} build`,
): Promise<void> {
  const target = targets.length === 0 ? [] : ['--target', ...targets];
  await steps.step(name, ['cmake', '--build', '--preset', preset, ...target, '--', '-k', '0'], {
    cwd: root,
    heavy: true,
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
