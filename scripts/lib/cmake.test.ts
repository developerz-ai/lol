import { afterEach, beforeEach, describe, expect, test } from 'bun:test';
import { mkdirSync, mkdtempSync, readFileSync, rmSync, writeFileSync } from 'node:fs';
import { tmpdir } from 'node:os';
import { join } from 'node:path';
import { configure, DEPS_RECORD, dependencySet } from './cmake';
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
    expect(line(fake.calls[0] ?? [])).toBe(
      'timeout -k 30s 2700s cmake --preset asan --log-level=WARNING --fresh',
    );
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
    writeFileSync(join(build, DEPS_RECORD), `${dependencySet(root)}\n`);
    // always=true: rerun even with build.ninja, as bin/check does for asan/tidy/tsan.
    const fake = fakeRunner(() => ({}));
    await configure(harness(fake), root, 'asan', compiler, true);
    expect(line(fake.calls[0] ?? [])).toBe(
      'timeout -k 30s 2700s cmake --preset asan --log-level=WARNING',
    );
  });

  test('an unchanged cache with build.ninja and no always skips configure', async () => {
    const toolchain = join(root, 'vcpkg.cmake');
    writeFileSync(toolchain, '');
    writeFileSync(join(build, 'CMakeCache.txt'), cache(toolchain));
    writeFileSync(join(build, 'build.ninja'), '');
    writeFileSync(join(build, DEPS_RECORD), `${dependencySet(root)}\n`);
    const fake = fakeRunner(() => ({}));
    await configure(harness(fake), root, 'asan', compiler);
    expect(fake.calls).toHaveLength(0);
  });

  test('another dependency set forces a fresh configure, and the new one is recorded', async () => {
    const toolchain = join(root, 'vcpkg.cmake');
    writeFileSync(toolchain, '');
    writeFileSync(join(build, 'CMakeCache.txt'), cache(toolchain));
    writeFileSync(join(build, 'build.ninja'), '');
    writeFileSync(join(root, 'vcpkg.json'), '{"dependencies":["isocline"]}');
    writeFileSync(join(build, DEPS_RECORD), `${dependencySet(root)}\n`);
    // An overlay port gains a patch: the cached package paths point into the old tree.
    mkdirSync(join(root, 'vcpkg-ports', 'isocline'), { recursive: true });
    writeFileSync(join(root, 'vcpkg-ports', 'isocline', 'paste.patch'), 'new');
    const fake = fakeRunner(() => ({}));
    await configure(harness(fake), root, 'asan', compiler);
    expect(line(fake.calls[0] ?? [])).toBe(
      'timeout -k 30s 2700s cmake --preset asan --log-level=WARNING --fresh',
    );
    expect(readFileSync(join(build, DEPS_RECORD), 'utf8').trim()).toBe(dependencySet(root));
    // Recorded: the next run builds on it.
    const again = fakeRunner(() => ({}));
    await configure(harness(again), root, 'asan', compiler);
    expect(again.calls).toHaveLength(0);
  });

  test('a cache without build.ninja is checked against the record too', async () => {
    const toolchain = join(root, 'vcpkg.cmake');
    writeFileSync(toolchain, '');
    writeFileSync(join(build, 'CMakeCache.txt'), cache(toolchain));
    writeFileSync(join(build, DEPS_RECORD), 'an-older-set\n');
    const fake = fakeRunner(() => ({}));
    await configure(harness(fake), root, 'asan', compiler);
    expect(line(fake.calls[0] ?? [])).toBe(
      'timeout -k 30s 2700s cmake --preset asan --log-level=WARNING --fresh',
    );
  });

  test('a build dir from before the record configures fresh once', async () => {
    const toolchain = join(root, 'vcpkg.cmake');
    writeFileSync(toolchain, '');
    writeFileSync(join(build, 'CMakeCache.txt'), cache(toolchain));
    writeFileSync(join(build, 'build.ninja'), '');
    const fake = fakeRunner(() => ({}));
    await configure(harness(fake), root, 'asan', compiler);
    expect(line(fake.calls[0] ?? [])).toContain('--fresh');
  });
});

describe('dependencySet', () => {
  let root: string;
  beforeEach(() => {
    root = mkdtempSync(join(tmpdir(), 'lol-deps-'));
  });
  afterEach(() => rmSync(root, { recursive: true, force: true }));

  test('bin/lib.sh computes the same hash, so bin/dev and bin/test share the record', async () => {
    writeFileSync(join(root, 'vcpkg.json'), '{"name":"lol"}\n');
    writeFileSync(join(root, 'vcpkg-configuration.json'), '{}\n');
    mkdirSync(join(root, 'vcpkg-ports', 'isocline'), { recursive: true });
    mkdirSync(join(root, 'vcpkg-ports', 'a-port'), { recursive: true });
    writeFileSync(join(root, 'vcpkg-ports', 'isocline', 'portfile.cmake'), 'x');
    writeFileSync(join(root, 'vcpkg-ports', 'isocline', 'Key.patch'), 'y');
    writeFileSync(join(root, 'vcpkg-ports', 'a-port', 'usage'), 'z');
    const lib = join(import.meta.dir, '..', '..', 'bin', 'lib.sh');
    const sh = Bun.spawnSync(['bash', '-c', 'source "$1" && deps_hash', 'bash', lib], {
      cwd: root,
    });
    expect(sh.exitCode).toBe(0);
    expect(sh.stdout.toString().trim()).toBe(dependencySet(root));
  });

  test('a port file changes it', () => {
    mkdirSync(join(root, 'vcpkg-ports', 'p'), { recursive: true });
    writeFileSync(join(root, 'vcpkg-ports', 'p', 'a.patch'), 'one');
    const before = dependencySet(root);
    writeFileSync(join(root, 'vcpkg-ports', 'p', 'a.patch'), 'two');
    expect(dependencySet(root)).not.toBe(before);
  });
});
