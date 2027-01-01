import { afterAll, expect, test } from 'bun:test';
import { mkdtempSync, rmSync } from 'node:fs';
import { tmpdir } from 'node:os';
import { join } from 'node:path';
import { fingerprintOf, hostKeyText, keyTypeOf } from './connect';

const home = mkdtempSync(join(tmpdir(), 'relay-host-keys-'));
afterAll(() => rmSync(home, { recursive: true }));

const keygen = async (...args: readonly string[]): Promise<string> => {
  const child = Bun.spawn(['ssh-keygen', ...args], { stdout: 'pipe', stderr: 'inherit' });
  const text = await new Response(child.stdout).text();
  expect(await child.exited).toBe(0);
  return text;
};

test('each kind of host key has the name and the fingerprint OpenSSH prints for it', async () => {
  for (const kind of ['ed25519', 'ecdsa', 'rsa']) {
    const file = join(home, `ssh_host_${kind}_key`);
    await keygen('-q', '-t', kind, '-N', '', '-C', 'root@box', '-f', file);
    const [type, body = ''] = (await Bun.file(`${file}.pub`).text()).split(' ');
    const blob = Buffer.from(body, 'base64');
    expect(hostKeyText(blob)).toBe(`${type} ${body}`);
    const printed = await keygen('-lf', `${file}.pub`);
    expect(printed).toMatch(/^\d+ SHA256:\S+ root@box \(\w+\)\n$/);
    expect(printed).toContain(` ${fingerprintOf(blob)} `);
    expect(printed).toContain(`(${keyTypeOf(hostKeyText(blob))})`);
  }
});
