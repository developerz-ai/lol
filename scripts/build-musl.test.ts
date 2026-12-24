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

test('the owner builds, and so does the root of a rootless container', async () => {
  expect(await start(1001, '1001:1002')).toEqual(['builds in HOME=/caller']);
  expect(await start(0, '0:0')).toEqual(['apk', 'builds in HOME=/caller']);
});
