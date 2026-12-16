import { afterEach, beforeEach, describe, expect, test } from 'bun:test';
import { mkdirSync, mkdtempSync, rmSync, writeFileSync } from 'node:fs';
import { tmpdir } from 'node:os';
import { join } from 'node:path';
import { configure } from './cmake';
import { fakeRunner, line } from './fake-runner';
import { Steps } from './log';

describe('configure', () => {
  let root: string;
  let build: string;
  let out: string[];

  beforeEach(() => {
    root = mkdtempSync(join(tmpdir(), 'lol-cmake-'));
    build = join(root, 'build', 'asan');
    mkdirSync(build, { recursive: true });
    out = [];
  });
  afterEach(() => rmSync(root, { recursive: true, force: true }));

  // CMakeCache stores the invocation path Bun.which resolves to, not the bare name.
  const compiler = {
    cxx: Bun.which('g++-14') ?? 'g++-14',
    cc: Bun.which('gcc-14') ?? 'gcc-14',
  };
  // A held slot, so the command is the same on a box with `heavy` and on one without.
  const env = { ULTIMATE_HEAVY_HOLD: '/x' };
  const harness = (fake: ReturnType<typeof fakeRunner>) =>
    new Steps({ script: 'bin/t', root, run: fake.run, env, write: (t) => out.push(t) });

  /** A cache whose compiler paths match the probe, so only the toolchain decides freshness. */
  const cache = (toolchain: string): string =>
    [
      `CMAKE_CXX_COMPILER:FILEPATH=${compiler.cxx}`,
      `CMAKE_C_COMPILER:FILEPATH=${compiler.cc}`,
      `CMAKE_TOOLCHAIN_FILE:FILEPATH=${toolchain}`,
    ].join('\n');

  test('a toolchain file from a deleted temp HOME forces a fresh configure', async () => {
    // The fleet's failure: build/ persists, each run's vcpkg root (and so this path) is new.
    const stale = join(root, 'deleted-home', 'vcpkg.cmake');
    writeFileSync(join(build, 'CMakeCache.txt'), cache(stale));
    const fake = fakeRunner(() => ({}));
    await configure(harness(fake), root, 'asan', compiler, true);
    expect(fake.calls).toHaveLength(1);
    expect(line(fake.calls[0] ?? [])).toBe('cmake --preset asan --log-level=WARNING --fresh');
  });

  test('a stale toolchain also refreshes an incremental configure with build.ninja', async () => {
    const stale = join(root, 'deleted-home', 'vcpkg.cmake');
    writeFileSync(join(build, 'CMakeCache.txt'), cache(stale));
    writeFileSync(join(build, 'build.ninja'), '');
    const fake = fakeRunner(() => ({}));
    await configure(harness(fake), root, 'asan', compiler);
    expect(line(fake.calls[0] ?? [])).toContain('--fresh');
  });

  test('an existing toolchain and compiler configure again without --fresh', async () => {
    const toolchain = join(root, 'vcpkg.cmake');
    writeFileSync(toolchain, '');
    writeFileSync(join(build, 'CMakeCache.txt'), cache(toolchain));
    writeFileSync(join(build, 'build.ninja'), '');
    // always=true: rerun even with build.ninja, as bin/check does for asan/tidy/tsan.
    const fake = fakeRunner(() => ({}));
    await configure(harness(fake), root, 'asan', compiler, true);
    expect(line(fake.calls[0] ?? [])).toBe('cmake --preset asan --log-level=WARNING');
  });

  test('an unchanged cache with build.ninja and no always skips configure', async () => {
    const toolchain = join(root, 'vcpkg.cmake');
    writeFileSync(toolchain, '');
    writeFileSync(join(build, 'CMakeCache.txt'), cache(toolchain));
    writeFileSync(join(build, 'build.ninja'), '');
    const fake = fakeRunner(() => ({}));
    await configure(harness(fake), root, 'asan', compiler);
    expect(fake.calls).toHaveLength(0);
  });
});
