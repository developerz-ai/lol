// scripts/old-update.ts with a stand-in "old lol": a shell script that updates itself through the
// fake GitHub with curl, the way the real one does through its proxy and CA settings.

import { afterAll, beforeAll, expect, test } from 'bun:test';
import { mkdirSync, mkdtempSync, rmSync, writeFileSync } from 'node:fs';
import { tmpdir } from 'node:os';
import { join } from 'node:path';
import { gzipSync } from 'node:zlib';
import { run } from './lib/exec';
import { type FakeGithub, fakeGithub, releaseJson, tryUpdate } from './old-update';

const scratch = mkdtempSync(join(tmpdir(), 'lol-old-update-test-'));
let github: FakeGithub;
beforeAll(async () => {
  github = await fakeGithub(scratch);
});
afterAll(() => {
  github.stop();
  rmSync(scratch, { recursive: true, force: true });
});

// Fetches the release and its .gz like lol does, and installs it over itself when gzip takes it.
const OLD = `#!/bin/sh
set -eu
case "$1" in
-v) echo "lol 0.0.1" ;;
update)
  get() { curl -q -fsS --proxy "$HTTPS_PROXY" --cacert "$SSL_CERT_FILE" "$@"; }
  url=$(get https://api.github.com/repos/developerz-ai/lol/releases/latest | sed 's/.*"browser_download_url":"\\([^"]*x86_64.gz\\)".*/\\1/')
  get "$url" | gzip -dc > "$0.new" || { echo "lol: corrupt download" >&2; exit 1; }
  chmod 755 "$0.new"; mv "$0.new" "$0"; echo "lol 0.0.1 → 0.2.0" ;;
esac
`;
const NEW =
  '#!/bin/sh\ncase "$1" in -v) echo "lol 0.2.0" ;; update) echo "lol 0.2.0 is up to date" ;; esac\n';

function candidate(name: string, gz: Buffer): string {
  const dir = join(scratch, name);
  mkdirSync(dir);
  writeFileSync(join(dir, 'lol-linux-x86_64.gz'), gz);
  writeFileSync(join(dir, 'SHA256SUMS'), 'sums\n');
  return dir;
}

test('the release object names every file under api.github.com, and a dash makes a pre-release', () => {
  const r = releaseJson('v0.2.0-rc.1', ['SHA256SUMS', 'lol-linux-x86_64.gz']);
  expect(r.tag_name).toBe('v0.2.0-rc.1');
  expect(r.prerelease).toBe(true);
  expect(r.assets).toEqual([
    { name: 'SHA256SUMS', browser_download_url: 'https://api.github.com/dl/SHA256SUMS' },
    {
      name: 'lol-linux-x86_64.gz',
      browser_download_url: 'https://api.github.com/dl/lol-linux-x86_64.gz',
    },
  ]);
  expect(releaseJson('v0.2.0', []).prerelease).toBe(false);
});

test('a candidate the old binary takes passes: new version, then up to date', async () => {
  const old = join(scratch, 'old-ok');
  writeFileSync(old, OLD, { mode: 0o755 });
  const dir = candidate('good', gzipSync(NEW));
  expect(await tryUpdate(old, 'v0.2.0', dir, github, scratch)).toBe('');
});

test('a candidate the old binary refuses fails, with its words', async () => {
  const old = join(scratch, 'old-refuses');
  writeFileSync(old, OLD, { mode: 0o755 });
  const dir = candidate('bad', Buffer.from('not gzip at all'));
  const why = await tryUpdate(old, 'v0.2.0', dir, github, scratch);
  expect(why).toStartWith('lol update: exit 1');
  expect(why).toContain('corrupt download');
});

test('an update that installs another version fails', async () => {
  const old = join(scratch, 'old-wrong');
  writeFileSync(old, OLD, { mode: 0o755 });
  const dir = candidate('wrong', gzipSync(NEW.replace('lol 0.2.0"', 'lol 0.1.9"')));
  expect(await tryUpdate(old, 'v0.2.0', dir, github, scratch)).toContain('lol -v');
});

test('the proxy lets through api.github.com only', async () => {
  github.serve('v0.2.0', candidate('other', gzipSync(NEW)));
  const r = await run([
    'curl',
    '-q',
    '-sS',
    '--noproxy',
    '',
    '--proxy',
    github.proxy,
    'https://example.com/',
  ]);
  expect(r.code).not.toBe(0);
  expect(github.refused).toContain('example.com:443');
});

test('an old binary that is not older fails: nothing was updated', async () => {
  const old = join(scratch, 'old-same');
  writeFileSync(old, NEW, { mode: 0o755 });
  expect(
    await tryUpdate(old, 'v0.2.0', candidate('same', gzipSync(NEW)), github, scratch),
  ).toStartWith('lol update did nothing');
});
