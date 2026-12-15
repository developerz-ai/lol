import { expect, test } from 'bun:test';
import { mkdirSync, mkdtempSync, rmSync, writeFileSync } from 'node:fs';
import { tmpdir } from 'node:os';
import { join } from 'node:path';
import type { ScriptExit } from './exit';
import { fakeRunner } from './fake-runner';
import { ccFor, needCxx, needVcpkg, pickCxx } from './toolchain';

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

test('C twins', () => {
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
