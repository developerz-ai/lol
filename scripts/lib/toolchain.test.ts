import { describe, expect, test } from 'bun:test';
import { mkdirSync, mkdtempSync, readFileSync, rmSync, symlinkSync, writeFileSync } from 'node:fs';
import { tmpdir } from 'node:os';
import { join } from 'node:path';
import { CI_GCC } from '../syntax';
import type { ScriptExit } from './exit';
import { fakeRunner } from './fake-runner';
import {
  candidates,
  ccFor,
  configureLine,
  installCxx,
  isClang,
  jobs,
  needCxx,
  needVcpkg,
  pickCxx,
  waitingJobs,
} from './toolchain';

test('Clang is told by its name or by what it links to, never by a directory', () => {
  const dir = mkdtempSync(join(tmpdir(), 'lol-clang-tools-'));
  try {
    for (const program of ['clang-19', 'x86_64-g++-14', 'ccache'])
      writeFileSync(join(dir, program), '', { mode: 0o755 });
    const links = { 'c++': 'clang-19', 'g++-14': 'x86_64-g++-14', 'clang++-19': 'ccache' };
    for (const [name, to] of Object.entries(links)) symlinkSync(to, join(dir, name));
    expect(Object.keys(links).map((name) => isClang(join(dir, name)))).toEqual([true, false, true]);
    expect(isClang('/opt/clang-tools/bin/g++-14')).toBe(false); // not there: by its name alone
  } finally {
    rmSync(dir, { recursive: true, force: true });
  }
});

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

// Failure first: with GCC 14 and 16 on one machine the gate asked 16, and was red where CI was green.
test("CI's GCC comes before a newer one, in the shell's list too", () => {
  const gccs = candidates('linux').filter((cxx) => /^g\+\+-/.test(cxx));
  expect(gccs).toEqual([`g++-${CI_GCC}`, 'g++-15', 'g++-16']);
  const lib = readFileSync(join(import.meta.dir, '../../bin/lib.sh'), 'utf8');
  expect(lib).toContain(`candidates="${candidates('linux').join(' ')}"`);
  expect(lib).toContain(`candidates="${candidates('darwin').join(' ')}"`);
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
  // Failure first: with one end-to-end case a core, CI's four cores had nothing to do for a third of
  // the time under ASan and a quarter under TSan.
  test('cases that wait: a quarter more than the cores, and never more than LOL_JOBS', () => {
    expect([1, 3, 4, 8].map((cores) => waitingJobs({}, cores))).toEqual([1, 3, 5, 10]);
    expect(waitingJobs({ LOL_JOBS: '4' }, 8)).toBe(4);
    expect(waitingJobs({ LOL_JOBS: '0' }, 4)).toBe(5);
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
