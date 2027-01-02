// ci/build-musl.sh with fake `id`, `stat`, `apk`, `chown` and `su-exec` on PATH: who builds, so that
// nothing under build/ is left to a user who cannot delete it.

import { afterAll, expect, test } from 'bun:test';
import { cpSync, mkdirSync, mkdtempSync, readFileSync, rmSync, writeFileSync } from 'node:fs';
import { tmpdir } from 'node:os';
import { join } from 'node:path';
import { run } from './lib/exec';

const scratch = mkdtempSync(join(tmpdir(), 'lol-build-musl-'));
afterAll(() => rmSync(scratch, { recursive: true, force: true }));

/** Runs the script until it hands over or reads vcpkg.json, whichever comes first. */
async function start(uid: number, owner: string) {
  const dir = mkdtempSync(join(scratch, 'run-'));
  const calls = join(dir, 'calls');
  writeFileSync(calls, '');
  mkdirSync(join(dir, 'bin'));
  cpSync(join(import.meta.dir, '..', 'ci'), join(dir, 'ci'), { recursive: true });
  const fakes = {
    id: `echo ${uid}`,
    stat: `echo ${owner}`,
    apk: `echo apk >> '${calls}'`,
    mkdir: `echo "mkdir $*" >> '${calls}'`,
    chown: `echo "chown $*" >> '${calls}'`,
    'su-exec': `echo "su-exec $*" >> '${calls}'`,
    jq: `echo "builds in HOME=$HOME" >> '${calls}'; exit 1`,
  };
  for (const [name, body] of Object.entries(fakes))
    writeFileSync(join(dir, 'bin', name), `#!/bin/sh\n${body}\n`, { mode: 0o755 });
  const PATH = `${join(dir, 'bin')}:${process.env['PATH']}`;
  await run(['sh', 'ci/build-musl.sh'], {
    cwd: dir,
    env: { PATH, HOME: '/caller', LOL_VERSION: '0.1.0' },
  });
  return readFileSync(calls, 'utf8').trim().split('\n');
}

test("root installs the tools, gives back an earlier run's build and hands over to the owner", async () => {
  expect(await start(0, '1001:1002')).toEqual([
    'apk',
    'mkdir -p /tmp/build-musl build/dist-linux',
    'chown 1001:1002 /tmp/build-musl build',
    'chown -R 1001:1002 build/dist-linux',
    'su-exec 1001:1002 env HOME=/tmp/build-musl sh ci/build-musl.sh',
  ]);
});

/** What a build asks of ccache, up to the check of the binary, which there is none of here. */
async function ccacheCalls(env: Readonly<Record<string, string>>): Promise<string[]> {
  const dir = mkdtempSync(join(scratch, 'ccache-'));
  const calls = join(dir, 'calls');
  writeFileSync(calls, '');
  mkdirSync(join(dir, 'bin'));
  mkdirSync(join(dir, 'vcpkg', '.git'), { recursive: true });
  cpSync(join(import.meta.dir, '..', 'ci'), join(dir, 'ci'), { recursive: true });
  const fakes = {
    id: 'echo 1001',
    jq: 'echo base',
    git: ':',
    cmake: 'sleep 1',
    ccache: `echo "$*" >> '${calls}'`,
    file: 'echo no binary',
  };
  for (const [name, body] of Object.entries(fakes))
    writeFileSync(join(dir, 'bin', name), `#!/bin/sh\n${body}\n`, { mode: 0o755 });
  writeFileSync(join(dir, 'vcpkg', '.lol-bootstrapped'), 'base');
  writeFileSync(join(dir, 'vcpkg', 'vcpkg'), '', { mode: 0o755 });
  const PATH = `${join(dir, 'bin')}:${process.env['PATH']}`;
  const VCPKG_ROOT = join(dir, 'vcpkg');
  const r = await run(['sh', 'ci/build-musl.sh'], {
    cwd: dir,
    env: { PATH, VCPKG_ROOT, LOL_VERSION: '0.1.0', CI: undefined, ...env },
  });
  expect(r.stderr).toContain('is not fully static');
  return readFileSync(calls, 'utf8').trim().split('\n');
}

// Failure first: with two generations at its limit ccache swept 154 times in one build and dropped
// what that build was about to ask for: 74 hits of 306, 722 s (53265929586).
test('CI keeps the objects this build used and no older one; a laptop keeps all of its ccache', async () => {
  const inCi = await ccacheCalls({ CI: 'true' });
  expect(inCi.slice(0, 2)).toEqual(['--zero-stats', '--show-stats']);
  const age = /^--evict-older-than (\d+)s$/.exec(inCi[2] ?? '')?.[1];
  expect(Number(age)).toBeGreaterThanOrEqual(1);
  expect(Number(age)).toBeLessThan(60);
  expect(await ccacheCalls({})).toEqual(['--zero-stats', '--show-stats']);
});

test('the owner builds, and so does the root of a rootless container', async () => {
  expect(await start(1001, '1001:1002')).toEqual(['builds in HOME=/caller']);
  expect(await start(0, '0:0')).toEqual(['apk', 'builds in HOME=/caller']);
});
