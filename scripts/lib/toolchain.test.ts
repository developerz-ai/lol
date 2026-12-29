import { describe, expect, test } from 'bun:test';
import { mkdirSync, mkdtempSync, rmSync, writeFileSync } from 'node:fs';
import { tmpdir } from 'node:os';
import { join } from 'node:path';
import type { ScriptExit } from './exit';
import { fakeRunner } from './fake-runner';
import {
  candidates,
  ccFor,
  configureLine,
  installCxx,
  jobs,
  needCxx,
  needVcpkg,
  pickCxx,
} from './toolchain';

test('a $CXX that cannot build the probe is refused with 75, not replaced', async () => {
  const fake = fakeRunner(() => ({ code: 1, stderr: 'fatal error: print: No such file' }));
  expect(await pickCxx(fake.run, { CXX: 'g++-13' })).toBeUndefined();
  const error = (await needCxx(fake.run, 'bin/x', { CXX: 'g++-13' }).catch(
    (e: unknown) => e,
  )) as ScriptExit;
  expect(error.code).toBe(75);
  expect(error.message).toContain('(CXX=g++-13 is too old)');
});

test('a capable $CXX is kept, with its C twin', async () => {
  const fake = fakeRunner((argv) => (argv[0] === 'clang++-19' ? {} : undefined));
  expect(await pickCxx(fake.run, { CXX: 'clang++-19' })).toEqual({
    cxx: 'clang++-19',
    cc: 'clang-19',
  });
  expect(fake.calls[0]).toContain('-fsyntax-only');
});

test('a proven compiler is not probed again; another one, or none proven, is', async () => {
  const here = Bun.which('sh') ?? ''; // any program that is there
  const picked = { cxx: 'sh', cc: 'sh' };
  const fake = fakeRunner(() => ({}));
  expect(await pickCxx(fake.run, { CXX: 'sh' }, here)).toEqual(picked);
  expect(fake.calls).toEqual([]);
  for (const proven of [undefined, '/opt/other/sh']) {
    expect(await pickCxx(fake.run, { CXX: 'sh' }, proven)).toEqual(picked);
    expect(fake.calls.splice(0)).toHaveLength(1);
  }
});

test('on macOS only Homebrew LLVM is looked for, and named when it is missing', () => {
  for (const cxx of candidates('darwin')) expect(cxx).toMatch(/^\/opt\/homebrew\/opt\/llvm/);
  expect(installCxx('darwin')).toBe('brew install llvm@22');
  expect(candidates('linux')).toContain('g++-14');
  expect(installCxx('linux')).toContain('apt-get');
});

test('C twins', () => {
  expect(ccFor('/opt/homebrew/opt/llvm@22/bin/clang++')).toBe(
    '/opt/homebrew/opt/llvm@22/bin/clang',
  );
  expect(ccFor('g++-14')).toBe('gcc-14');
  expect(ccFor('clang++')).toBe('clang');
});

test('needVcpkg refuses a missing vcpkg with 75, and exports VCPKG_ROOT when present', () => {
  const env: Record<string, string | undefined> = { HOME: '/nonexistent-home' };
  const error = (() => {
    try {
      needVcpkg('bin/x', env);
    } catch (e) {
      return e as ScriptExit;
    }
    return undefined;
  })();
  expect(error?.code).toBe(75);
  const dir = mkdtempSync(join(tmpdir(), 'lol-vcpkg-'));
  try {
    writeFileSync(join(dir, 'vcpkg'), '');
    const present: Record<string, string | undefined> = { VCPKG_ROOT: dir };
    expect(needVcpkg('bin/x', present)).toBe(dir);
    const home: Record<string, string | undefined> = { HOME: dir };
    mkdirSync(join(dir, '.cache', 'lol-vcpkg'), { recursive: true });
    writeFileSync(join(dir, '.cache', 'lol-vcpkg', 'vcpkg'), '');
    needVcpkg('bin/x', home);
    expect(home['VCPKG_ROOT']).toBe(join(dir, '.cache', 'lol-vcpkg'));
  } finally {
    rmSync(dir, { recursive: true, force: true });
  }
});

test('Bash and Bun find the same vcpkg across disposable homes', () => {
  const dir = mkdtempSync(join(tmpdir(), 'lol cache-'));
  const cwd = join(import.meta.dir, '../..');
  const code = `import { configureLine, needVcpkg } from './scripts/lib/toolchain';
console.log(needVcpkg('x')); console.log(configureLine('debug'));`;
  const cache = join(dir, 'cache');
  const persistent = join(cache, 'lol-vcpkg');
  const override = join(dir, 'custom vcpkg');
  try {
    for (const home of [join(dir, 'home-a'), join(dir, 'home-b')]) {
      const fallback = join(home, '.cache', 'lol-vcpkg');
      for (const root of [fallback, persistent, override]) {
        mkdirSync(root, { recursive: true });
        writeFileSync(join(root, 'vcpkg'), '', { mode: 0o700 });
      }
      for (const [vars, root, hint] of [
        [{ XDG_CACHE_HOME: `${cache}/` }, persistent, `VCPKG_ROOT="${persistent}" `],
        [{ XDG_CACHE_HOME: cache, VCPKG_ROOT: '' }, persistent, `VCPKG_ROOT="${persistent}" `],
        [{ XDG_CACHE_HOME: cache, VCPKG_ROOT: override }, override, ''],
        [{ XDG_CACHE_HOME: 'relative' }, fallback, `VCPKG_ROOT="${fallback}" `],
        [{ XDG_CACHE_HOME: '' }, fallback, `VCPKG_ROOT="${fallback}" `],
        [{}, fallback, `VCPKG_ROOT="${fallback}" `],
      ] as const) {
        const env = { PATH: process.env['PATH'] ?? '', HOME: home, ...vars };
        for (const lib of ['bin/lib.sh', 'bench/lib.sh']) {
          const shell = Bun.spawnSync(
            ['bash', '-ec', 'source "$1"; need_vcpkg; printf "%s\\n" "$VCPKG_ROOT"', 'x', lib],
            { cwd, env },
          );
          expect(shell.stderr.toString()).toBe('');
          expect(shell.exitCode).toBe(0);
          expect(shell.stdout.toString()).toBe(`${root}\n`);
        }
        // Empty or relative XDG values are inputs to lol, not cache locations for the test runner.
        const bun = Bun.spawnSync([process.execPath, '-e', code], {
          cwd,
          env: { ...env, BUN_RUNTIME_TRANSPILER_CACHE_PATH: '0' },
        });
        expect(bun.stderr.toString()).toBe('');
        expect(bun.exitCode).toBe(0);
        expect(bun.stdout.toString()).toBe(`${root}\n${hint}cmake --preset debug\n`);
      }
      rmSync(home, { recursive: true });
    }
  } finally {
    rmSync(dir, { recursive: true, force: true });
  }
});

describe('jobs', () => {
  test('a bad LOL_JOBS never means zero jobs or more than the cores', () => {
    expect(jobs({ LOL_JOBS: '0' }, 8)).toBe(8);
    expect(jobs({ LOL_JOBS: 'x' }, 8)).toBe(8);
    expect(jobs({ LOL_JOBS: '32' }, 8)).toBe(8);
  });
  test('the cores, capped by LOL_JOBS', () => {
    expect(jobs({}, 8)).toBe(8);
    expect(jobs({ LOL_JOBS: '3' }, 8)).toBe(3);
  });
});

test('the C twin of a compiler given as a path is in the same directory, not the C++ one again', () => {
  expect(ccFor('/usr/bin/g++-16')).toBe('/usr/bin/gcc-16');
  expect(ccFor('/usr/lib/llvm-19/bin/clang++')).toBe('/usr/lib/llvm-19/bin/clang');
  expect(ccFor('/opt/g++/bin/clang++-19')).toBe('/opt/g++/bin/clang-19');
});

test('configureLine: needVcpkg() adds VCPKG_ROOT for the children, the line is for the shell', () => {
  const code = `import { configureLine, needVcpkg } from ${JSON.stringify(join(import.meta.dir, 'toolchain.ts'))};
needVcpkg('x'); console.log(process.env.VCPKG_ROOT, configureLine('debug'));`;
  const home = mkdtempSync(join(tmpdir(), 'lol home-'));
  try {
    mkdirSync(join(home, '.cache/lol-vcpkg'), { recursive: true });
    writeFileSync(join(home, '.cache/lol-vcpkg/vcpkg'), '');
    const env = { PATH: process.env['PATH'] ?? '', HOME: home };
    const at = `${home}/.cache/lol-vcpkg`;
    const { stdout } = Bun.spawnSync([process.execPath, '-e', code], { env });
    expect(stdout.toString()).toBe(`${at} VCPKG_ROOT="${at}" cmake --preset debug\n`); // a blank in it
  } finally {
    rmSync(home, { recursive: true, force: true });
  }
});

test('configureLine: works in a shell without VCPKG_ROOT, and for a seat', () => {
  expect(configureLine('asan', { VCPKG_ROOT: '/v' })).toBe('cmake --preset asan');
  expect(configureLine('debug', { HOME: '/h' })).toBe(
    'VCPKG_ROOT=/h/.cache/lol-vcpkg cmake --preset debug',
  );
  expect(configureLine('debug@web', { VCPKG_ROOT: '/v' })).toBe(
    'LOL_BUILD_SUFFIX=@web cmake --preset debug',
  );
});
