// ci/ssh-sign.sh makes the SSH signature of SHA256SUMS with OpenSSL alone: the judge here is
// ssh-keygen itself, asked as install.sh asks it.
import { afterAll, beforeAll, expect, test } from 'bun:test';
import { mkdtempSync, readFileSync, rmSync, writeFileSync } from 'node:fs';
import { tmpdir } from 'node:os';
import { join } from 'node:path';

const root = join(import.meta.dir, '..');
let dir = '';

const sh = (command: string): { code: number | null; out: string; err: string } => {
  const r = Bun.spawnSync(['sh', '-euc', command], { cwd: dir });
  return { code: r.exitCode, out: r.stdout.toString(), err: r.stderr.toString() };
};
const sign = (key: string): ReturnType<typeof sh> =>
  sh(`sh '${root}/ci/ssh-sign.sh' ${key} SHA256SUMS > SHA256SUMS.sshsig`);
const verify = (): number | null =>
  sh('ssh-keygen -Y verify -f signers -I lol -n lol-release -s SHA256SUMS.sshsig < SHA256SUMS')
    .code;

beforeAll(() => {
  dir = mkdtempSync(join(tmpdir(), 'lol-ssh-sign-'));
  expect(sh('openssl genpkey -algorithm ed25519 -out key.pem').code).toBe(0);
  const der = Bun.spawnSync(['openssl', 'pkey', '-in', 'key.pem', '-pubout', '-outform', 'DER'], {
    cwd: dir,
  }).stdout;
  const name = Buffer.from('\0\0\0\x0bssh-ed25519\0\0\0\x20', 'latin1');
  const key = Buffer.concat([name, der.subarray(-32)]).toString('base64');
  writeFileSync(join(dir, 'signers'), `lol namespaces="lol-release" ssh-ed25519 ${key}\n`);
});
afterAll(() => rmSync(dir, { recursive: true, force: true }));

test('a key that is not Ed25519 signs nothing', () => {
  writeFileSync(join(dir, 'SHA256SUMS'), 'abc  lol-linux-x86_64.gz\n');
  expect(
    sh('openssl genpkey -algorithm EC -pkeyopt ec_paramgen_curve:P-256 -out ec.pem').code,
  ).toBe(0);
  expect(sign('ec.pem').code).not.toBe(0);
});

test('ssh-keygen takes the signature, and not over a changed file', () => {
  writeFileSync(join(dir, 'SHA256SUMS'), 'abc  lol-linux-x86_64.gz\n');
  expect(sign('key.pem')).toEqual({ code: 0, out: '', err: '' });
  expect(verify()).toBe(0);
  writeFileSync(join(dir, 'SHA256SUMS'), 'abd  lol-linux-x86_64.gz\n');
  expect(verify()).not.toBe(0);
});

test('install.sh asks for the same signer and purpose', () => {
  expect(readFileSync(join(root, 'install.sh'), 'utf8')).toContain('-I lol -n lol-release');
});
