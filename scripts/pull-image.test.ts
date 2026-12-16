// ci/pull-image.sh with fake `docker`, `timeout` and `sleep` on PATH: which registries it asks, in what
// order, and what it prints for `docker run`.

import { afterAll, expect, test } from 'bun:test';
import { chmodSync, mkdtempSync, readFileSync, rmSync, writeFileSync } from 'node:fs';
import { tmpdir } from 'node:os';
import { join } from 'node:path';
import { run } from './lib/exec';

const script = join(import.meta.dir, '..', 'ci', 'pull-image.sh');
const scratch = mkdtempSync(join(tmpdir(), 'lol-pull-image-'));
afterAll(() => rmSync(scratch, { recursive: true, force: true }));

/** Runs the script; `docker pull` succeeds from call number `succeedsAt` on. */
async function pull(image: string, succeedsAt: number) {
  const dir = mkdtempSync(join(scratch, 'run-'));
  const calls = join(dir, 'calls');
  writeFileSync(calls, '');
  const fake = (name: string, body: string) => {
    writeFileSync(join(dir, name), `#!/bin/sh\n${body}\n`);
    chmodSync(join(dir, name), 0o755);
  };
  // Like the real one, `docker pull -q` writes the image name to stdout.
  fake('docker', `echo pulled; [ "$(grep -c pull '${calls}')" -ge ${succeedsAt} ]`);
  fake('timeout', `echo "timeout $*" >> '${calls}'; shift; exec "$@"`);
  fake('sleep', `echo "sleep $1" >> '${calls}'`);
  const r = await run(['sh', script, image], { env: { PATH: `${dir}:${process.env['PATH']}` } });
  return { ...r, calls: readFileSync(calls, 'utf8').trim().split('\n') };
}

const round = (image: string) =>
  ['docker.io', 'mirror.gcr.io', 'public.ecr.aws/docker'].map(
    (registry) => `timeout 300 docker pull -q ${registry}/library/${image}`,
  );

test('fails after three rounds when every registry refuses, with nothing to run on stdout', async () => {
  const r = await pull('alpine:3.23', 99);
  expect(r.code).toBe(1);
  expect(r.stdout).toBe('');
  expect(r.stderr).toContain('no registry served alpine:3.23');
  const one = round('alpine:3.23');
  expect(r.calls).toEqual([...one, 'sleep 15', ...one, 'sleep 45', ...one, 'sleep 0']);
});

test('falls back to a mirror, keeping the digest', async () => {
  const image = `alpine:3.23@sha256:${'a'.repeat(64)}`;
  const r = await pull(image, 2);
  expect(r.code).toBe(0);
  expect(r.stdout).toBe(`mirror.gcr.io/library/${image}\n`);
  expect(r.calls).toEqual(round(image).slice(0, 2));
});

test('comes back to Docker Hub after a round in which all refused', async () => {
  const r = await pull('debian:12', 4);
  expect(r.stdout).toBe('docker.io/library/debian:12\n');
  expect(r.calls).toEqual([
    ...round('debian:12'),
    'sleep 15',
    'timeout 300 docker pull -q docker.io/library/debian:12',
  ]);
});

test('refuses to run without an image', async () => {
  const r = await run(['sh', script]);
  expect(r.code).not.toBe(0);
  expect(r.stderr).toContain('usage');
});
