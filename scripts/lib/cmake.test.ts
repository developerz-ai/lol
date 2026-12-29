import { afterEach, beforeEach, describe, expect, test } from 'bun:test';
import {
  mkdirSync,
  mkdtempSync,
  readdirSync,
  readFileSync,
  rmSync,
  statSync,
  utimesSync,
  writeFileSync,
} from 'node:fs';
import { tmpdir } from 'node:os';
import { dirname, join } from 'node:path';
import {
  BUILD_LOCK,
  buildDir,
  buildName,
  configure,
  DEPS_RECORD,
  dependencySet,
  lockBuild,
  provenCxx,
  TREE_USED,
  useSeat,
} from './cmake';
import type { ScriptExit } from './exit';
import { fakeRunner, line } from './fake-runner';
import { tryLock } from './lock';
import { Steps } from './log';
import { vcpkgRoot } from './toolchain';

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
    // A fleet build can outlive a toolchain installed in its old run HOME.
    const stale = join(root, 'deleted-home', 'vcpkg.cmake');
    writeFileSync(join(build, 'CMakeCache.txt'), cache(stale));
    const fake = fakeRunner(() => ({}));
    await configure(harness(fake), root, 'asan', compiler, true);
    expect(fake.calls).toHaveLength(1);
    expect(line(fake.calls[0] ?? [])).toBe(
      'timeout -k 30s 2700s cmake --preset asan --log-level=WARNING --fresh',
    );
  });

  test('a persistent cache lets ASan configure normally after HOME rollover', async () => {
    const firstHome = join(root, 'first-home');
    const nextHome = join(root, 'next-home');
    const xdg = join(root, 'persistent-cache');
    const toolchain = (HOME: string) =>
      join(vcpkgRoot({ HOME, XDG_CACHE_HOME: xdg }), 'scripts/buildsystems/vcpkg.cmake');
    const cached = toolchain(firstHome);
    mkdirSync(firstHome);
    mkdirSync(nextHome);
    mkdirSync(dirname(cached), { recursive: true });
    writeFileSync(cached, '');
    writeFileSync(join(build, 'CMakeCache.txt'), cache(cached));
    writeFileSync(join(build, 'build.ninja'), '');
    writeFileSync(join(build, DEPS_RECORD), `${dependencySet(root)}\n`);

    rmSync(firstHome, { recursive: true });
    const fake = fakeRunner(() => ({}));
    await configure(harness(fake), root, 'asan', compiler, true);
    expect(line(fake.calls[0] ?? [])).toBe(
      'timeout -k 30s 2700s cmake --preset asan --log-level=WARNING',
    );
    expect(toolchain(nextHome)).toBe(cached);
  });

  test('a stale toolchain also refreshes an incremental configure with build.ninja', async () => {
    const stale = join(root, 'deleted-home', 'vcpkg.cmake');
    writeFileSync(join(build, 'CMakeCache.txt'), cache(stale));
    writeFileSync(join(build, 'build.ninja'), '');
    const fake = fakeRunner(() => ({}));
    await configure(harness(fake), root, 'asan', compiler);
    expect(line(fake.calls[0] ?? [])).toContain('--fresh');
  });

  test('a shared vcpkg tree somebody deleted is unpacked again: a fresh configure', async () => {
    const toolchain = join(root, 'vcpkg.cmake');
    writeFileSync(toolchain, '');
    const tree = join(root, 'trees', '0123456789abcdef');
    mkdirSync(tree, { recursive: true });
    writeFileSync(
      join(build, 'CMakeCache.txt'),
      `${cache(toolchain)}\nLOL_SHARED_VCPKG_DIR:INTERNAL=${tree}\n`,
    );
    writeFileSync(join(build, 'build.ninja'), '');
    writeFileSync(join(build, DEPS_RECORD), `${dependencySet(root)}\n`);
    const there = fakeRunner(() => ({}));
    await configure(harness(there), root, 'asan', compiler);
    expect(there.calls).toEqual([]);
    // Another clone's bin/doctor --prune sees no build dir of ours, only this.
    expect(readdirSync(tree)).toEqual([TREE_USED]);
    // Each later build says so again, one that configures nothing too: it goes by the age.
    const old = new Date(Date.now() - 30 * 86_400_000);
    utimesSync(join(tree, TREE_USED), old, old);
    await configure(harness(there), root, 'asan', compiler);
    expect(there.calls).toEqual([]);
    expect(Date.now() - statSync(join(tree, TREE_USED)).mtimeMs).toBeLessThan(86_400_000);
    rmSync(tree, { recursive: true });
    const gone = fakeRunner(() => ({}));
    await configure(harness(gone), root, 'asan', compiler);
    expect(line(gone.calls[0] ?? [])).toContain('--preset asan --log-level=WARNING --fresh');
  });

  test('a download that a server could not serve is tried again; another failure is not', async () => {
    const said = (code: string) => `error: curl operation failed with response code ${code}.`;
    const busy = fakeRunner(() => (busy.calls.length < 3 ? { code: 1, stdout: said('503') } : {}));
    await configure(harness(busy), root, 'asan', compiler, true, [1, 1]);
    expect(busy.calls).toHaveLength(3);
    expect(out.join('')).toContain('a server could not serve a download: again in');
    const down = fakeRunner(() => ({ code: 1, stdout: said('502') }));
    const tried = configure(harness(down), root, 'asan', compiler, true, [1, 1]);
    await expect(tried).rejects.toThrow('asan configure is red');
    expect(down.calls).toHaveLength(3);
    const wrong = fakeRunner(() => ({ code: 1, stdout: said('404') }));
    const once = configure(harness(wrong), root, 'asan', compiler, true, [1, 1]);
    await expect(once).rejects.toThrow('asan configure is red');
    expect(wrong.calls).toHaveLength(1);
  });

  test('each file that decides the vcpkg tree configures again: a port, a triplet of our own', async () => {
    const toolchain = join(root, 'vcpkg.cmake');
    writeFileSync(toolchain, '');
    writeFileSync(join(build, 'CMakeCache.txt'), cache(toolchain));
    writeFileSync(join(build, 'build.ninja'), '');
    const inputs = ['vcpkg.json', 'vcpkg-ports/foo/a.patch', 'ci/triplets/x64-linux.cmake'];
    for (const path of inputs) {
      mkdirSync(dirname(join(root, path)), { recursive: true });
      writeFileSync(join(root, path), 'old');
    }
    for (const path of inputs) {
      writeFileSync(join(build, DEPS_RECORD), `${dependencySet(root)}\n`);
      const same = fakeRunner(() => ({}));
      await configure(harness(same), root, 'asan', compiler);
      expect([path, same.calls.length]).toEqual([path, 0]);
      writeFileSync(join(root, path), 'new');
      const changed = fakeRunner(() => ({}));
      await configure(harness(changed), root, 'asan', compiler);
      expect([path, changed.calls.length]).toEqual([path, 1]);
    }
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
    expect(said).toEqual([`  waiting for bin/test (pid ${process.pid}) to leave build/debug\n`]);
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
