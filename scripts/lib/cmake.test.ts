import { afterEach, beforeEach, describe, expect, test } from 'bun:test';
import { mkdirSync, mkdtempSync, readFileSync, rmSync, writeFileSync } from 'node:fs';
import { tmpdir } from 'node:os';
import { join } from 'node:path';
import {
  BUILD_LOCK,
  buildDir,
  buildName,
  configure,
  DEPS_RECORD,
  dependencySet,
  lockBuild,
  provenCxx,
  useSeat,
} from './cmake';
import type { ScriptExit } from './exit';
import { fakeRunner, line } from './fake-runner';
import { tryLock } from './lock';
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

  test('only a build dir these scripts configured proves its compiler', () => {
    writeFileSync(join(build, 'CMakeCache.txt'), cache(''));
    expect(provenCxx(root, 'asan')).toBeUndefined(); // by hand: nobody probed it
    writeFileSync(join(build, DEPS_RECORD), 'a set\n');
    expect(provenCxx(root, 'asan')).toBe(compiler.cxx);
    expect(provenCxx(root, 'debug')).toBeUndefined();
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

describe('LOL_SEAT', () => {
  test('a name that would not be one directory name is bad usage', () => {
    for (const bad of ['a/b', '../x', 'a b', 'A', '-x', '@x', '.', 'x'.repeat(33)]) {
      let code = 0;
      try {
        useSeat('bin/test', { LOL_SEAT: bad });
      } catch (error) {
        code = (error as ScriptExit).code;
      }
      expect({ bad, code }).toEqual({ bad, code: 64 });
    }
  });

  test('a seat builds in build/<preset>@<name>, and its children are told', () => {
    const env: Record<string, string | undefined> = { LOL_SEAT: 'ui-2' };
    expect(useSeat('bin/test', env)).toBe('@ui-2');
    expect(env['LOL_BUILD_SUFFIX']).toBe('@ui-2');
    expect(buildName('debug', env)).toBe('debug@ui-2');
    expect(buildDir('/r', 'asan', env)).toBe('/r/build/asan@ui-2');
  });

  test('without one nothing changes, whatever a parent run left in the environment', () => {
    for (const seat of [undefined, '']) {
      const env: Record<string, string | undefined> = {
        LOL_SEAT: seat,
        LOL_BUILD_SUFFIX: '@old',
      };
      expect(useSeat('bin/test', env)).toBe('');
      expect('LOL_BUILD_SUFFIX' in env).toBe(false);
      expect(buildDir('/r', 'debug', env)).toBe('/r/build/debug');
    }
  });

  test('the presets build where buildDir says: binaryDir reads the exported suffix', () => {
    const presets = readFileSync(join(import.meta.dir, '..', '..', 'CMakePresets.json'), 'utf8');
    const suffix = ['$env{', 'LOL_BUILD_SUFFIX}'].join('');
    const preset = ['$', '{presetName}'].join('');
    expect(presets).toContain(`/build/${preset}${suffix}"`);
  });
});

describe('lockBuild', () => {
  let root: string;
  let said: string[];
  let steps: Steps;
  beforeEach(() => {
    root = mkdtempSync(join(tmpdir(), 'lol-build-lock-'));
    said = [];
    const { run } = fakeRunner(() => ({}));
    steps = new Steps({ script: 'bin/t', root, run, env: {}, write: (t) => said.push(t) });
  });
  afterEach(() => rmSync(root, { recursive: true, force: true }));

  /** A box with the queue, no slot held: each step queues. */
  const queueing = { env: {}, which: () => '/usr/bin/heavy', pollMs: 1 };
  /** The same box, this run inside a slot (`heavy bin/check`). */
  const inSlot = { ...queueing, env: { ULTIMATE_HEAVY_HOLD: '/x' } };

  test('a second run waits for the first, says for whom, then has the dir', async () => {
    const first = await lockBuild(steps, root, 'debug', 'bin/test', queueing);
    let got = false;
    const second = lockBuild(steps, root, 'debug', 'bin/check', queueing).then((lock) => {
      got = true;
      return lock;
    });
    while (said.length === 0) await Bun.sleep(1);
    expect(got).toBe(false);
    first[Symbol.dispose]();
    (await second)[Symbol.dispose]();
    expect(said).toEqual([
      `  waiting for bin/test (pid ${process.pid}) to leave build/debug (LOL_SEAT=<name> builds apart)\n`,
    ]);
  });

  test('another preset, or another seat, does not wait', async () => {
    using _a = await lockBuild(steps, root, 'debug', 'bin/test', queueing);
    using _b = await lockBuild(steps, root, 'asan', 'bin/check', queueing);
    const env = { LOL_BUILD_SUFFIX: '@ui' };
    using _c = await lockBuild(steps, root, 'debug', 'bin/test', { ...queueing, env });
    expect(said).toEqual([]);
  });

  test('inside a heavy slot, a holder that still queues is refused: waiting could deadlock', async () => {
    using _held = await lockBuild(steps, root, 'debug', 'bin/test', queueing);
    const error = (await lockBuild(steps, root, 'debug', 'bin/check', inSlot).catch(
      (e: unknown) => e,
    )) as ScriptExit;
    expect(error.code).toBe(75);
    expect(error.message).toContain('LOL_SEAT=<name>');
  });

  test('a dead holder is no reason to refuse: its note outlives it', async () => {
    const path = join(root, 'build', 'debug', BUILD_LOCK);
    // Held by someone who has not written its note yet, over a dead run's.
    const held = tryLock(path, JSON.stringify({ pid: 2 ** 30, script: 'bin/test', queues: true }));
    const mine = lockBuild(steps, root, 'debug', 'bin/check', inSlot);
    while (said.length === 0) await Bun.sleep(1);
    expect(said[0]).toContain('waiting for another run to leave build/debug');
    held?.[Symbol.dispose]();
    (await mine)[Symbol.dispose]();
  });

  test("bin/lib.sh's take_build means the same directory and the same lock (bin/dev, bin/mem)", async () => {
    const lib = join(import.meta.dir, '..', '..', 'bin', 'lib.sh');
    const take = (seat: string, more: Record<string, string | undefined> = {}) =>
      Bun.spawn(
        ['bash', '-c', 'source "$1" && take_build debug && echo "$build_dir"', 'bin/dev', lib],
        {
          cwd: root,
          env: { ...process.env, ULTIMATE_HEAVY_HOLD: undefined, LOL_SEAT: seat, ...more },
          stdout: 'pipe',
          stderr: 'pipe',
        },
      );
    const env = { LOL_BUILD_SUFFIX: '@ui' };
    const held = await lockBuild(steps, root, 'debug', 'bin/test', { ...queueing, env });
    const waiting = take('ui');
    const first = await waiting.stderr.getReader().read();
    expect(new TextDecoder().decode(first.value)).toContain('waiting for another run to leave');
    // Inside a heavy slot it must not wait: the holder may be waiting for a slot itself.
    const slotted = take('ui', { ULTIMATE_HEAVY_HOLD: '/x' });
    expect(await new Response(slotted.stderr).text()).toMatch(
      /^bin\/dev: build\/debug@ui is in use by another run, .*LOL_SEAT=<name>/,
    );
    expect(await slotted.exited).toBe(75);
    held[Symbol.dispose]();
    expect(await new Response(waiting.stdout).text()).toBe('build/debug@ui\n');
    const bad = take('a/b');
    expect(await bad.exited).toBe(64);
  });

  test('take_build never keeps the lock of a directory that was pruned while it waited', async () => {
    const lib = join(import.meta.dir, '..', '..', 'bin', 'lib.sh');
    const dir = join(root, 'build', 'debug');
    const doctor = await lockBuild(steps, root, 'debug', 'bin/doctor', queueing);
    // Holds the build dir until its stdin closes, as bin/dev does for as long as it runs.
    const dev = Bun.spawn(
      ['bash', '-c', 'source "$1" && take_build debug && echo locked && cat', 'bin/dev', lib],
      {
        cwd: root,
        env: { ...process.env, ULTIMATE_HEAVY_HOLD: undefined, LOL_SEAT: undefined },
        stdin: 'pipe',
        stdout: 'pipe',
        stderr: 'pipe',
      },
    );
    await dev.stderr.getReader().read(); // it waits
    rmSync(dir, { recursive: true });
    doctor[Symbol.dispose]();
    await dev.stdout.getReader().read(); // it has a lock: the one the next run asks for?
    const next = tryLock(join(dir, BUILD_LOCK));
    dev.stdin.end();
    await dev.exited;
    expect(next).toBeUndefined();
  });

  test('take_build: a directory gone before its lock is open is made again; another error ends it', async () => {
    const lib = join(import.meta.dir, '..', '..', 'bin', 'lib.sh');
    // bin/doctor renames the directory away right after the first mkdir.
    const race = `mkdir() { command mkdir "$@"; [[ -e raced ]] || { : >raced; rm -r "$2"; }; }`;
    const take = (before: string) =>
      Bun.spawnSync(
        [
          'bash',
          '-c',
          `set -euo pipefail; source "$1"; ${before}; take_build debug; echo locked`,
          'bin/dev',
          lib,
        ],
        { cwd: root, env: { ...process.env, LOL_SEAT: undefined }, timeout: 4000 },
      );
    const raced = take(race);
    expect([raced.stdout.toString(), raced.stderr.toString()]).toEqual(['locked\n', '']);
    rmSync(join(root, 'build'), { recursive: true });
    mkdirSync(join(root, 'build', 'debug', BUILD_LOCK), { recursive: true }); // not a file
    const bad = take(':');
    expect(bad.exitCode).toBe(1);
    expect(bad.stderr.toString()).toContain('Is a directory');
  });

  test('Ctrl-C ends the wait', async () => {
    using _held = await lockBuild(steps, root, 'debug', 'bin/test', queueing);
    const stop = new AbortController();
    const waiting = lockBuild(steps, root, 'debug', 'bin/check', {
      ...queueing,
      signal: stop.signal,
    }).catch((e: unknown) => e);
    while (said.length === 0) await Bun.sleep(1);
    stop.abort();
    expect(((await waiting) as ScriptExit).code).toBe(130);
  });
});
