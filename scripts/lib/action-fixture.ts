// What action.yml installs and runs in a test: a release of a fake lol, signed with a throwaway key,
// for the repo's own install.sh. scripts/action.test.ts and ci.yml's `action` job both use it.

import { createHash, generateKeyPairSync, sign } from 'node:crypto';
import { copyFileSync, mkdirSync, readFileSync, writeFileSync } from 'node:fs';
import { join } from 'node:path';
import { gzipSync } from 'node:zlib';

const TARGETS = ['linux-x86_64', 'linux-aarch64'];

/** It notes how it was started in $FAKE_LOL, then does what $FAKE_LOL/run.sh says. */
const fakeLol = (version: string): string => `#!/bin/sh
[ "$1" != --version ] || { echo 'lol ${version}'; exit 0; }
printf '%s\\0' "$@" > "$FAKE_LOL/args"
cat > "$FAKE_LOL/stdin"
env > "$FAKE_LOL/env"
. "$FAKE_LOL/run.sh"
`;

/** install.sh with its release key swapped for `pem`. */
function withKey(installSh: string, pem: string): string {
  const swapped = installSh.replace(
    /-----BEGIN PUBLIC KEY-----[\s\S]*?-----END PUBLIC KEY-----/,
    pem.trim(),
  );
  if (swapped === installSh) throw new Error('install.sh holds no public key');
  return swapped;
}

/** Signed releases of the fake lol under `dir`, as LOL_RELEASES_URL lays them out: each version
 * by its tag, the last one as the latest too. The result is the public key that verifies them. */
export function publish(dir: string, versions: readonly string[]): string {
  const { publicKey, privateKey } = generateKeyPairSync('ed25519');
  const release = (path: string, version: string): void => {
    const at = join(dir, path);
    mkdirSync(at, { recursive: true });
    const gz = gzipSync(fakeLol(version));
    const sum = createHash('sha256').update(gz).digest('hex');
    const sums = TARGETS.map((t) => `${sum}  lol-${t}.gz\n`).join('');
    for (const t of TARGETS) writeFileSync(join(at, `lol-${t}.gz`), gz);
    writeFileSync(join(at, 'SHA256SUMS'), sums);
    writeFileSync(join(at, 'SHA256SUMS.sig'), sign(null, Buffer.from(sums), privateKey));
  };
  for (const v of versions) release(`download/v${v}`, v);
  release('latest/download', versions.at(-1) ?? '');
  return publicKey.export({ type: 'spki', format: 'pem' }).toString();
}

/** What a run of lol prints with --json, and how it ends: the run.sh of the fake. */
export function runs(exit: number, events: readonly object[]): string {
  const lines = events.map((e) => JSON.stringify(e)).join('\n');
  return `cat <<'LOL_EVENTS'\n${lines}\nLOL_EVENTS\nexit ${exit}\n`;
}

export const QUESTION = {
  q: 'Which host serves the docs?',
  options: ['Pages', 'Netlify'],
  why: 'the deploy job differs',
};

/** One run per exit code, as lol -p --json ends it (docs/idea/15-contracts.md § 6). */
export function ending(exit: number): string {
  const url = 'https://github.com/me/shop/pull/12';
  const spent = { t: 'status', tokens: 9000, cost_usd: 0.08776, prs: [0, 1] };
  const report = [
    'The tags are listed.',
    'stopped: the judge gave no verdict',
    '--max-cost needs a priced model',
    'stopped: --max-cost reached',
    'Needs input: lol stopped to ask.\nAnswer and go on: lol -p --resume=id:13',
  ][exit];
  const before = {
    0: [{ t: 'tool_result', agent: 'main', id: 'a', ok: true, summary: `created PR #12 ${url}` }],
    4: [{ t: 'ask', questions: [QUESTION], continue: 'lol -p --resume=id:13' }],
  }[exit];
  return runs(exit, [
    { t: 'session', id: '13', models: { main: 'openrouter/some-model' } },
    ...(before ?? []),
    ...(exit === 2 ? [] : [spent]),
    { t: 'done', exit, report },
  ]);
}

/** Under `dir`: action/ as a runner checks it out, its install.sh trusting only the releases beside
 * it, in releases/. */
export function layOut(dir: string, versions: readonly string[]): void {
  const root = join(import.meta.dir, '../..');
  const pem = publish(join(dir, 'releases'), versions);
  mkdirSync(join(dir, 'action/ci'), { recursive: true });
  for (const file of ['action.yml', 'ci/action.sh'])
    copyFileSync(join(root, file), join(dir, 'action', file));
  const installSh = readFileSync(join(root, 'install.sh'), 'utf8');
  writeFileSync(join(dir, 'action/install.sh'), withKey(installSh, pem));
}

// bun scripts/lib/action-fixture.ts <dir>: all of it for ci.yml's `action` job, and exit-<n>/, the
// $FAKE_LOL of a run that ends with n.
if (import.meta.main) {
  const [, , dir] = process.argv;
  if (dir === undefined) throw new Error('usage: action-fixture.ts <dir>');
  layOut(dir, ['9.9.9']);
  for (const exit of [0, 1, 2, 3, 4]) {
    mkdirSync(join(dir, `exit-${exit}`), { recursive: true });
    writeFileSync(join(dir, `exit-${exit}`, 'run.sh'), ending(exit));
  }
}
