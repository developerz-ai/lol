import { afterAll, expect, setDefaultTimeout, test } from 'bun:test';
import { stat } from 'node:fs/promises';
import type { Gate } from './ssh/gate';
import { keyPair, startHost } from './testing/host';
import { closeLeft, startSshd } from './testing/sshd';

setDefaultTimeout(120_000);
afterAll(closeLeft);

const FILE = '.ssh/authorized_keys';

/** A connected host whose member changes from `old` to `key` when told to. */
const start = async (options: { readonly gate?: Gate } = {}) => {
  const sshd = await startSshd();
  const it = startHost(sshd, { againMs: 60_000, ...options });
  const old = keyPair();
  it.key = old;
  sshd.accept.add(old.publicKey);
  it.host.open();
  await it.until(() => it.host.box().state === 'setup' || it.host.box().state === 'online');
  return {
    it,
    sshd,
    old: old.publicKey,
    host: it.host,
    change: () => {
      it.key = keyPair();
      sshd.accept.add(it.key.publicKey);
      return it.key.publicKey;
    },
    [Symbol.asyncDispose]: async () => {
      await it.host.close();
      await sshd[Symbol.asyncDispose]();
    },
  };
};

test('the old key stays as long as the new one is not there, or does not sign in', async () => {
  await using at = await start();
  const now = at.change();
  await at.sshd.write(FILE, `${at.old}\n`);
  await expect(at.host.distrust(at.old, { leaving: false })).rejects.toThrow(
    'new key is not on this server',
  );
  // One that is only mentioned, or commented out, lets nobody in.
  const text = `${at.old}\n# ${now}\ncommand="echo ${now}" ssh-rsa AAAA x\n`;
  await at.sshd.write(FILE, text);
  await expect(at.host.distrust(at.old, { leaving: false })).rejects.toThrow(
    'new key is not on this server',
  );

  await at.sshd.write(FILE, `${at.old}\n${now}\n`);
  at.sshd.accept.delete(now);
  await expect(at.host.distrust(at.old, { leaving: false })).rejects.toThrow(
    'does not accept your key',
  );
  expect(await at.sshd.read(FILE)).toBe(`${at.old}\n${now}\n`);
});

test('every line of that key goes, and every other byte stays', async () => {
  await using at = await start();
  const now = at.change();
  const [type, blob] = at.old.split(' ');
  const other = keyPair().publicKey;
  const kept = [
    '# mine',
    `from="10.0.0.0/8,*.example.com",command="echo \\"hi there\\" ${type} ${blob}" ${other} me@home`,
    '',
    `no-pty ${now}`,
    `# ${at.old}`,
    `ssh-rsa ${blob} not the same type`,
    `${type} ${blob}AA longer`,
  ];
  const lines = [
    kept[0],
    `${type} ${blob} another comment`,
    ...kept.slice(1, 4),
    `from="1.2.3.4",environment="A=b c"   ${type}\t${blob}`,
    ...kept.slice(4),
    `${type} ${blob}`,
  ];
  await at.sshd.write(`dot/keys`, `${lines.join('\n')}\n`, 0o640);
  await at.sshd.shell('mkdir -p .ssh && ln -s ../dot/keys .ssh/authorized_keys');
  const before = await stat(`${at.sshd.home}/dot/keys`);
  await at.host.distrust(at.old, { leaving: false });
  expect(await at.sshd.read('dot/keys')).toBe(`${kept.join('\n')}\n`);
  const after = await stat(`${at.sshd.home}/dot/keys`);
  expect([after.mode, after.uid, after.gid]).toEqual([before.mode, before.uid, before.gid]);
  expect(await at.sshd.shell('readlink .ssh/authorized_keys; ls dot')).toBe('../dot/keys\nkeys\n');
  // It signed in anew for that, with the new key.
  expect(at.sshd.logins).toEqual(['publickey ok', 'publickey ok']);
});

test('a key that is not there is no error, and changes nothing', async () => {
  await using at = await start();
  const now = at.change();
  await at.sshd.write(FILE, `${now}\r\n`);
  const before = await stat(`${at.sshd.home}/${FILE}`);
  await at.host.distrust(at.old, { leaving: false });
  expect((await stat(`${at.sshd.home}/${FILE}`)).ino).toBe(before.ino);
  expect(await at.sshd.read(FILE)).toBe(`${now}\r\n`);
});

test('a member who sets the key they already have keeps it on the server', async () => {
  await using at = await start();
  await at.sshd.write(FILE, `${at.old}\n`);
  // The same key with another comment is the same key.
  at.it.key = { ...at.it.key, publicKey: `${at.old.split(' ', 2).join(' ')} renamed` };
  await expect(at.host.distrust(at.old, { leaving: false })).rejects.toThrow('it stays there');
  at.it.key = { ...at.it.key, publicKey: '' };
  await expect(at.host.distrust(at.old, { leaving: false })).rejects.toThrow('it stays there');
  expect(await at.sshd.read(FILE)).toBe(`${at.old}\n`);
});

test('a member who is back at a key while it is taken off keeps it: asked as the command is sent', async () => {
  let wait: Promise<void> = Promise.resolve();
  let waits = 0;
  const gate: Gate = {
    size: 0,
    pass: async (_address, attempt) => {
      waits += 1;
      await wait;
      return attempt(() => undefined);
    },
  };
  await using at = await start({ gate });
  const { key } = at.it;
  const now = at.change();
  await at.sshd.write(FILE, `${at.old}\n${now}\n`);
  const { promise, resolve: go } = Promise.withResolvers<void>();
  wait = promise;
  waits = 0;
  const removed = at.host.distrust(at.old, { leaving: false });
  while (waits === 0) await Bun.sleep(1);
  at.it.key = key;
  go();
  await expect(removed).rejects.toThrow('it stays there');
  expect(await at.sshd.read(FILE)).toBe(`${at.old}\n${now}\n`);
});

test('who leaves takes the key along, and nothing else', async () => {
  await using at = await start();
  const other = keyPair().publicKey;
  await at.sshd.write(FILE, `${at.old}\n${other}`);
  await at.host.distrust(at.old, { leaving: true });
  expect(await at.sshd.read(FILE)).toBe(`${other}\n`);
  // The relay has already forgotten the member by then.
  await at.sshd.write(FILE, `${at.old}\n`);
  at.it.key = { ...keyPair(), publicKey: '', privateKey: '' };
  await at.host.distrust(at.old, { leaving: true });
  expect(await at.sshd.read(FILE)).toBe('');
});

test('a key is let in once, on a line of its own', async () => {
  await using at = await start();
  const key = keyPair();
  await at.sshd.write(FILE, `# ${key.publicKey}\nssh-rsa AAAA no line end`);
  await at.host.trust(key);
  await at.host.trust(key);
  expect(await at.sshd.read(FILE)).toBe(
    `# ${key.publicKey}\nssh-rsa AAAA no line end\n${key.publicKey}\n`,
  );
  at.sshd.cut();
  await at.it.until(() => at.it.host.box().state === 'offline');
  await expect(at.host.distrust(at.old, { leaving: true })).rejects.toThrow('not connected');
});
