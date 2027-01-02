// The C++ toolchain the build scripts need, found by probe, not by version string: Clang 19 on
// GCC 13's libstdc++ has no <print>, and Apple's libc++ no stop_token, so only compiling the library
// lol uses tells.

import { existsSync, realpathSync } from 'node:fs';
import { basename, join } from 'node:path';
import pkg from '../../package.json' with { type: 'json' };
import type { Runner } from './exec';
import { refuse } from './exit';

const PROBE = [
  '#include <expected>',
  '#include <print>',
  '#include <stop_token>',
  'int main() { std::println("{}", std::expected<bool, int>{std::stop_source{}.stop_possible()}.value()); }',
  '',
].join('\n');

/** Where Homebrew puts LLVM, the only compiler lol is built with on macOS (CMakeLists.txt): not
 * on PATH. */
export const BREW_LLVM = ['/opt/homebrew/opt/llvm@22/bin', '/opt/homebrew/opt/llvm/bin'] as const;

const BREW = BREW_LLVM.map((bin) => `${bin}/clang++`);

/**
 * In order of preference: CI's GCC, then the nearest to it, as the gate's verdict is to be CI's (a
 * newer one is asked every night, ci.yml's gcc-16). A distro's plain c++ is often GCC 13, so it
 * comes last. bin/lib.sh has the same list.
 */
const DISTRO = [
  'g++-14',
  'g++-15',
  'g++-16',
  'clang++-22',
  'clang++-21',
  'clang++-20',
  'clang++-19',
  'g++',
  'clang++',
] as const;

export const candidates = (platform: string = process.platform): readonly string[] =>
  platform === 'darwin' ? BREW : DISTRO;

/** The line that installs one. */
export const installCxx = (platform: string = process.platform): string =>
  platform === 'darwin' ? 'brew install llvm@22' : 'sudo apt-get install -y g++-14 (or clang-19)';

/** Where the PATH a child would get has a program: Bun.which alone reads the one this process started with. */
const onPath = (program: string): string | null =>
  Bun.which(program, { PATH: process.env['PATH'] ?? '' });

/** True when the compiler builds the C++23 library lol needs. */
export async function cxxOk(run: Runner, cxx: string): Promise<boolean> {
  const result = await run([cxx, '-std=c++23', '-x', 'c++', '-fsyntax-only', '-'], {
    input: PROBE,
  });
  return result.code === 0;
}

/** Whether a compiler, given as a name or a path, is Clang: by its own name or that of the program it
 * links to (a `c++` to clang++; ccache's links all end at ccache), never by a directory's. */
export function isClang(cxx: string): boolean {
  const found = onPath(cxx) ?? cxx;
  const program = existsSync(found) ? realpathSync(found) : found;
  return [cxx, program].some((path) => /clang/.test(basename(path)));
}

/** The C compiler that pairs with a C++ one, given as a name or a path (g++-14 → gcc-14,
 * /usr/bin/clang++-19 → /usr/bin/clang-19). */
export const ccFor = (cxx: string): string =>
  cxx.replace(/(^|\/)g\+\+(?=[^/]*$)/, '$1gcc').replace(/(^|\/)clang\+\+(?=[^/]*$)/, '$1clang');

/**
 * $CXX when it is capable, else the first capable candidate; undefined when none is. `proven` (a
 * path: provenCxx) passed the probe before and is not asked again: the probe takes 2 s of CPU, in
 * every run of the inner loop.
 */
export async function pickCxx(
  run: Runner,
  env: Readonly<Record<string, string | undefined>> = process.env,
  proven?: string,
): Promise<{ cxx: string; cc: string } | undefined> {
  const ok = async (cxx: string): Promise<boolean> =>
    (proven !== undefined && onPath(cxx) === proven) || (await cxxOk(run, cxx));
  const given = env['CXX'];
  if (given !== undefined && given !== '') {
    return (await ok(given)) ? { cxx: given, cc: env['CC'] ?? ccFor(given) } : undefined;
  }
  for (const cxx of candidates()) {
    if (onPath(cxx) !== null && (await ok(cxx))) return { cxx, cc: env['CC'] ?? ccFor(cxx) };
  }
  return undefined;
}

/** pickCxx, or refuse (exit 75) with the install line. */
export async function needCxx(
  run: Runner,
  script: string,
  env: Readonly<Record<string, string | undefined>> = process.env,
  proven?: string,
): Promise<{ cxx: string; cc: string }> {
  const picked = await pickCxx(run, env, proven);
  if (picked !== undefined) return picked;
  const old = env['CXX'] === undefined ? '' : `(CXX=${env['CXX']} is too old) `;
  throw refuse(`${script}: no GCC 14+ or Clang 19+ ${old}on PATH: ${installCxx()}, or set CXX`);
}

/** Refuse (exit 75) naming every missing tool. */
export function needTools(script: string, tools: readonly string[]): void {
  const missing = tools.filter((t) => onPath(t) === null);
  if (missing.length > 0) throw refuse(`${script}: missing ${missing.join(' ')}: run bin/setup`);
}

/** The Bun the scripts are written for: what CI has. */
export const NEEDS_BUN: string = pkg.engines.bun;

/** Refuse (exit 75) on an older Bun: its test runner lacks flags the scripts stage passes. */
export function needBun(script: string, version = Bun.version): void {
  if (!Bun.semver.satisfies(version, NEEDS_BUN))
    throw refuse(
      `${script}: bun ${version} is too old (package.json wants ${NEEDS_BUN}): bun upgrade`,
    );
}

export const vcpkgRoot = (
  env: Readonly<Record<string, string | undefined>> = process.env,
): string => env['VCPKG_ROOT'] ?? join(env['HOME'] ?? '', '.cache', 'lol-vcpkg');

/** The environment this was started with, before needVcpkg() adds to it for the children. */
const SHELL_ENV: Readonly<Record<string, string | undefined>> = { ...process.env };

/**
 * The line that configures build/<name> in the caller's shell: a seat's directory (`debug@<seat>`)
 * by its preset, and with VCPKG_ROOT where the shell has none, or CMake looks for vcpkg in /scripts.
 */
export function configureLine(
  name: string,
  env: Readonly<Record<string, string | undefined>> = SHELL_ENV,
): string {
  const [preset, seat] = name.split('@');
  return [
    ...(env['VCPKG_ROOT'] === undefined ? [`VCPKG_ROOT=${Bun.$.escape(vcpkgRoot(env))}`] : []),
    ...(seat === undefined ? [] : [`LOL_BUILD_SUFFIX=@${seat}`]),
    `cmake --preset ${preset}`,
  ].join(' ');
}

/**
 * Refuse (exit 75) when vcpkg is not bootstrapped; otherwise export VCPKG_ROOT for every child: the
 * presets read the toolchain file from it, and an unset one points CMake at /scripts/....
 */
export function needVcpkg(
  script: string,
  env: Record<string, string | undefined> = process.env,
): string {
  const root = vcpkgRoot(env);
  if (!existsSync(join(root, 'vcpkg')))
    throw refuse(`${script}: no vcpkg at ${root}: run bin/setup`);
  env['VCPKG_ROOT'] = root;
  return root;
}

/**
 * Parallel test and tidy processes: the machine's cores, capped by LOL_JOBS (a shared box sets
 * it). The presets keep 4 for a bare `ctest --preset`; the scripts pass this instead.
 */
export function jobs(env: Readonly<Record<string, string | undefined>>, cores: number): number {
  const cap = Number(env['LOL_JOBS']);
  return Number.isInteger(cap) && cap >= 1 ? Math.min(cap, cores) : cores;
}

/**
 * ctest's processes for the end-to-end suite, and for TSan's tests, most of which are that suite: a
 * quarter more than the cores. A case waits for lol, for git and for timers: with one a core, CI's
 * four cores were busy 67 % of the time under ASan and 76 % under TSan (run 52559514534).
 */
export const waitingJobs = (
  env: Readonly<Record<string, string | undefined>>,
  cores: number,
): number => jobs(env, Math.floor(cores * 1.25));
