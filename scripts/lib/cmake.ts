// The CMake and ninja plumbing every build script shares: configure (from scratch when the
// compiler or toolchain file changed), build that keeps going past a failing file, and which files
// a preset builds.

import { existsSync, readFileSync, realpathSync } from 'node:fs';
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

const real = (path: string): string => {
  try {
    return realpathSync(path);
  } catch {
    return path;
  }
};

/**
 * Configure build/<preset> when it has no build files (or always), and from scratch (--fresh)
 * when it was configured with another compiler than `cxx`, or when its cached toolchain file has
 * vanished: CMake would otherwise keep the old compiler silently (bin/ci gcc-14 grading with
 * whatever came first), or re-include a toolchain file from another box's deleted temp HOME and
 * fail at configure. Fleet boxes keep build/ but give each run a fresh vcpkg root. CC and CXX are
 * the pair the probe picked.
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
  const fresh = differs('CXX', cxx) || (cc !== '' && differs('C', cc)) || toolchainGone;
  if (!always && !fresh && existsSync(join(root, 'build', preset, 'build.ninja'))) return;
  await steps.step(
    `${preset} configure`,
    ['cmake', '--preset', preset, '--log-level=WARNING', ...(fresh ? ['--fresh'] : [])],
    // The probed pair, exported: with CXX unset CMake would pick the system default instead.
    { cwd: root, env: { CXX: cxx, CC: cc }, heavy: true },
  );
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
