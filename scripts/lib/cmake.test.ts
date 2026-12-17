// A sanitizer cache can keep the vcpkg toolchain path of an earlier ephemeral fleet home: VCPKG_ROOT
// changes, the compiler does not, and CMake silently reuses the stale toolchain. Fakes only: no real
// cmake, build or network (bunfig.toml seals the network for every scripts test).

import { afterEach, beforeEach, describe, expect, test } from 'bun:test';
import { mkdirSync, mkdtempSync, rmSync, writeFileSync } from 'node:fs';
import { tmpdir } from 'node:os';
import { dirname, join } from 'node:path';
import { cachedToolchain, configure } from './cmake';
import { fakeRunner, line } from './fake-runner';
import { Steps } from './log';

const CXX = 'g++-14';
const CC = 'gcc-14';
// CMakeCache stores the invocation path Bun.which resolves to, not the bare name. Using the same
// value here makes differs() false on a box with or without the compiler installed, so only the
// toolchain decides freshness.
const compiler = { cxx: Bun.which(CXX) ?? CXX, cc: Bun.which(CC) ?? CC };

describe('cmake configure: stale vcpkg toolchain', () => {
  let root: string;
  let out: string[];
  let currentVcpkg: string;
  let currentToolchain: string;
  let oldToolchain: string;
  let env: Record<string, string>;

  beforeEach(() => {
    root = mkdtempSync(join(tmpdir(), 'lol-cmake-'));
    out = [];
    currentVcpkg = join(root, 'fleet', 'vcpkg');
    currentToolchain = join(currentVcpkg, 'scripts', 'buildsystems', 'vcpkg.cmake');
    // A previous ephemeral home: a different path with the very same toolchain file name. It is
    // deliberately NOT created on disk, like a vcpkg root that no longer exists on this box.
    oldToolchain = join(root, 'old-fleet', 'vcpkg', 'scripts', 'buildsystems', 'vcpkg.cmake');
    mkdirSync(dirname(currentToolchain), { recursive: true });
    writeFileSync(currentToolchain, '# fake vcpkg toolchain\n');
    // Hold a slot so the fake command is identical whether or not `heavy` is installed.
    env = { GITHUB_ACTIONS: 'true', VCPKG_ROOT: currentVcpkg, ULTIMATE_HEAVY_HOLD: '/x' };
  });
  afterEach(() => rmSync(root, { recursive: true, force: true }));

  const cache = (toolchain: string): string => {
    const dir = join(root, 'build', 'asan');
    mkdirSync(dir, { recursive: true });
    writeFileSync(
      join(dir, 'CMakeCache.txt'),
      [
        `CMAKE_CXX_COMPILER:FILEPATH=${compiler.cxx}`,
        `CMAKE_C_COMPILER:FILEPATH=${compiler.cc}`,
        `CMAKE_TOOLCHAIN_FILE:FILEPATH=${toolchain}`,
        '',
      ].join('\n'),
    );
    return dir;
  };
  const runConfigure = (always: boolean, environment: Record<string, string | undefined> = env) => {
    const fake = fakeRunner(() => ({}));
    const steps = new Steps({
      script: 'bin/check',
      root,
      run: fake.run,
      env: environment,
      write: (t) => out.push(t),
    });
    return { fake, call: () => configure(steps, root, 'asan', compiler, always, environment) };
  };

  test('cachedToolchain reads CMAKE_TOOLCHAIN_FILE from the cache', () => {
    cache(oldToolchain);
    expect(cachedToolchain(root, 'asan')).toBe(oldToolchain);
  });

  test('a toolchain from another VCPKG_ROOT forces --fresh with unchanged compilers', async () => {
    cache(oldToolchain);
    const { fake, call } = runConfigure(true); // asan/tidy always reconfigure
    await call();
    expect(fake.calls).toHaveLength(1);
    expect(line(fake.calls[0] ?? [])).toBe('cmake --preset asan --log-level=WARNING --fresh');
  });

  test('a stale toolchain also refreshes an incremental configure with build.ninja', async () => {
    const dir = cache(oldToolchain);
    writeFileSync(join(dir, 'build.ninja'), '');
    const { fake, call } = runConfigure(false);
    await call();
    expect(line(fake.calls[0] ?? [])).toContain('--fresh');
  });

  test('a toolchain path that no longer exists also forces --fresh', async () => {
    const vanished = join(root, 'deleted-fleet', 'vcpkg', 'scripts', 'buildsystems', 'vcpkg.cmake');
    cache(vanished);
    const { fake, call } = runConfigure(false);
    await call();
    expect(line(fake.calls[0] ?? [])).toContain('--fresh');
  });

  test('a matching toolchain with unchanged compilers keeps its cache', async () => {
    const dir = cache(currentToolchain);
    rmSync(join(dir, 'build.ninja'), { force: true }); // no build files: configure runs, no --fresh
    const { fake, call } = runConfigure(false);
    await call();
    expect(line(fake.calls[0] ?? [])).toBe('cmake --preset asan --log-level=WARNING');
  });

  test('a matching toolchain with build files still skips configure', async () => {
    const dir = cache(currentToolchain);
    writeFileSync(join(dir, 'build.ninja'), '');
    const { fake, call } = runConfigure(false);
    await call();
    expect(fake.calls).toHaveLength(0);
  });
});
