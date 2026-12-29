import { expect, setDefaultTimeout, test } from 'bun:test';
import { mkdtemp, rm, writeFile } from 'node:fs/promises';
import { tmpdir } from 'node:os';
import { join } from 'node:path';
import { utils } from 'ssh2';
import { makeKey, readKey } from './keys';

// An RSA key takes its time on a busy machine.
setDefaultTimeout(120_000);

const temporary = async () => {
  const dir = await mkdtemp(join(tmpdir(), 'lol-key-'));
  return { dir, [Symbol.asyncDispose]: () => rm(dir, { recursive: true }) };
};

/** A key made by OpenSSH itself, as a member brings it. */
const made = async (type: string, passphrase: string): Promise<{ key: string; pub: string }> => {
  await using at = await temporary();
  const file = join(at.dir, 'k');
  await Bun.$`ssh-keygen -q -t ${type} -N ${passphrase} -C ${'me@example.com'} -f ${file}`.quiet();
  return { key: await Bun.file(file).text(), pub: await Bun.file(`${file}.pub`).text() };
};

test('what is no private key is refused, each with its reason', async () => {
  const { key, pub } = await made('ed25519', 'secret words');
  await expect(readKey('hello')).rejects.toThrow('no private SSH key');
  await expect(readKey(key.slice(0, 200))).rejects.toThrow('no private SSH key');
  await expect(readKey(pub)).rejects.toThrow('public half');
  await expect(readKey(key)).rejects.toThrow('has a passphrase');
  await expect(readKey(key, 'wrong')).rejects.toThrow('does not open');
});

for (const type of ['ed25519', 'ecdsa', 'rsa']) {
  test(`${type}: a brought key works without its passphrase from then on`, async () => {
    const { key, pub } = await made(type, 'secret words');
    const pair = await readKey(key.trim().replaceAll('\n', '\r\n'), 'secret words');
    expect(pair.source).toBe('brought');
    expect(pair.publicKey.split(' ').slice(0, 2)).toEqual(pub.split(' ').slice(0, 2));
    const again = utils.parseKey(pair.privateKey);
    if (again instanceof Error) throw again;
    const data = Buffer.from('sign this');
    const signature = again.sign(data);
    if (signature instanceof Error) throw signature;
    const open = utils.parseKey(pub);
    if (open instanceof Error) throw open;
    expect(open.verify(data, signature)).toBe(true);
    // OpenSSH reads it as well, so a member can take it elsewhere.
    await using at = await temporary();
    await writeFile(join(at.dir, 'k'), pair.privateKey, { mode: 0o600 });
    const read = await Bun.$`ssh-keygen -y -f ${join(at.dir, 'k')}`.text();
    expect(read.split(' ')[1]?.trim()).toBe(pub.split(' ')[1]?.trim() ?? '');
  });
}

test('a made key has the fingerprint OpenSSH gives it', async () => {
  const pair = await makeKey();
  const child = Bun.spawn(['ssh-keygen', '-l', '-f', '-'], { stdin: Buffer.from(pair.publicKey) });
  expect(await new Response(child.stdout).text()).toContain(pair.fingerprint);
  expect(pair).toMatchObject({
    source: 'made',
    publicKey: expect.stringMatching(/^ssh-ed25519 \S+ lol$/),
  });
});
