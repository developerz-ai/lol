// The CMake and ninja plumbing every build script shares: configure (from scratch when the
// compiler or toolchain file changed), build that keeps going past a failing file, and which files
// a preset builds.

import { createHash } from 'node:crypto';
import { existsSync, readdirSync, readFileSync, realpathSync, writeFileSync } from 'node:fs';
import { join } from 'node:path';
import type { Steps } from './log';

/** The C++ (or C) compiler a build dir was configured with, or undefined. */
export function cachedCompiler(
  root: string,
  preset: string,
  lang: 'CXX' | 'C' = 'CXX',
): string | undefined {
  const cache = join(root, 'build', preset, 'CMakeCache.txt');
  if (!existsSync(cache)) return undefined;
  return new RegExp(`^CMAKE_${lang}_COMPILER:[A-Z]*=(.+)$`, 'm').exec(
    readFileSync(cache, 'utf8'),
  )?.[1];
}

/** The vcpkg toolchain file a build dir was configured with, or undefined. */
export function cachedToolchain(root: string, preset: string): string | undefined {
  const cache = join(root, 'build', preset, 'CMakeCache.txt');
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

const real = (path: string): string => {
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
 * Configure build/<preset> when it has no build files (or always), and from scratch (--fresh)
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
  const dir = join(root, 'build', preset);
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
    { cwd: root, env: { CXX: cxx, CC: cc }, heavy: true, limitMs: CONFIGURE_LIMIT_MS },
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

/** The repo-relative files a preset's compile database builds. */
export function compiledFiles(root: string, preset: string): Set<string> {
  const db = join(root, 'build', preset, 'compile_commands.json');
  if (!existsSync(db)) return new Set();
  const entries = JSON.parse(readFileSync(db, 'utf8')) as { file: string }[];
  const prefix = `${real(root)}/`;
  return new Set(
    entries
      .map((e) => real(e.file))
      .filter((f) => f.startsWith(prefix))
      .map((f) => f.slice(prefix.length)),
  );
}

/** The environment a CMakePresets.json test preset sets (the sanitizer options), for a test run
 * that does not go through ctest. */
export function testPresetEnv(root: string, preset: string): Record<string, string> {
  const presets = JSON.parse(readFileSync(join(root, 'CMakePresets.json'), 'utf8')) as {
    testPresets?: { name: string; environment?: Record<string, string> }[];
  };
  return presets.testPresets?.find((p) => p.name === preset)?.environment ?? {};
}
