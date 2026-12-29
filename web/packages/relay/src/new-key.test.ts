// A member's key is replaced: what becomes of each server, on real ones, over a restart too.
import { afterAll, expect, setDefaultTimeout, test } from 'bun:test';
import type { Box } from '@web/protocol';
import { ssh } from './box';
import { Host } from './box/host';
import type { BoxHost, KeyPair } from './box/port';
import { type Gate, makeGate } from './box/ssh/gate';
import { furnish } from './box/testing/host';
import { closeLeft, type Sshd, type SshdOptions, startSshd } from './box/testing/sshd';
import { Member } from './member';
import { Store } from './store/store';
import { Uploads } from './uploads';

setDefaultTimeout(120_000);
afterAll(closeLeft);

const FILE = '.ssh/authorized_keys';
const DAY = 24 * 60 * 60_000;
const me = { uid: 'gh:1', login: 'ann', name: 'Ann', avatar: null };

/** A member of a relay with real connections, and servers that know the key they came with. */
const start = async (first?: KeyPair, gate: () => Gate = makeGate) => {
  await using made = new AsyncDisposableStack();
  const store = Store.open(':memory:', 'a secret that is long enough for this');
  const key = first ?? (await ssh.makeKey());
  const clock = { now: 1_800_000_000_000 };
  store.join(me, key, 1);
  const logs: string[] = [];
  const hosts = new Map<string, BoxHost>();
  const waiting = new Set<() => void>();
  const look = (): void => {
    for (const each of waiting) each();
  };
  const run = (): Member =>
    new Member(me, store.of(me.uid), {
      ssh: {
        ...ssh,
        host: (env, events) => {
          const host = new Host(
            env,
            {
              ...events,
              box: (box) => {
                events.box(box);
                look();
              },
            },
            { gate: gate(), pauses: [0], installer: 'file:///none' },
          );
          hosts.set(env.spec.id, host);
          return host;
        },
      },
      dial: async () => '127.0.0.1',
      notifier: { send: async () => 'sent' },
      uploads: new Uploads(() => clock.now),
      log: (line, thrown) => logs.push(`${line} ${thrown ?? ''}`),
      providers: {
        fetch: async () => new Response(null, { status: 404 }),
        dial: async () => '127.0.0.1',
        now: () => clock.now,
        sleep: async () => {},
        version: 'test',
        device: 'test',
        log: () => {},
      },
    });
  let member = run();
  made.defer(() => member.close(1001, 'over'));
  const servers = made.use(new AsyncDisposableStack());
  const all = made.move();
  return {
    store: store.of(me.uid),
    key,
    clock,
    logs,
    member: () => member,
    /** A server with the member's key in its file, on the list and connected. */
    async server(options: SshdOptions = {}, host = 'one.example.com', at?: Sshd) {
      const sshd = at ?? servers.use(await startSshd({ readsKeys: true, ...options }));
      if (at === undefined) {
        await furnish(sshd);
        await sshd.write(FILE, `# mine\n${key.publicKey}\n`);
      }
      const { id } = member.addBox({ host, port: sshd.port, user: 'dev' });
      return { id, sshd };
    },
    box: (id: string): Box => member.host(id).box(),
    until: (done: () => boolean): Promise<void> =>
      new Promise((resolve) => {
        const check = (): void => {
          if (!done()) return;
          waiting.delete(check);
          resolve();
        };
        waiting.add(check);
        check();
      }),
    async restart() {
      await member.close(1001, 'restart');
      member = run();
    },
    [Symbol.asyncDispose]: () => all.disposeAsync(),
  };
};
type World = Awaited<ReturnType<typeof start>>;

const online = (it: World, id: string) => it.until(() => it.box(id).state === 'online');
const away = async (it: World, id: string, sshd: Sshd) => {
  await sshd.listen(false);
  await it.until(() => it.box(id).state === 'offline');
};
/** It has the key of now, and the relay keeps no other for it. */
const settled = async (it: World, id: string): Promise<void> => {
  while (it.store.oldKeys(id).length > 0) await Bun.sleep(5);
  await online(it, id);
};

test('a server that was away lets its member in when it is back, and has the new key alone', async () => {
  await using it = await start();
  const { id, sshd } = await it.server();
  await online(it, id);
  await away(it, id, sshd);
  const key = await ssh.makeKey();
  await it.member().changeKey(key);
  expect(it.store.oldKey(id)?.until).toBe(it.clock.now + 30 * DAY);
  sshd.logins.length = 0;
  await sshd.listen(true);
  await settled(it, id);
  expect(await sshd.read(FILE)).toBe(`# mine\n${key.publicKey}\n`);
  expect(it.store.oldKey(id)).toBeNull();
  expect(sshd.logins).not.toContain('publickey no');
  expect(it.logs.join()).not.toMatch(/ssh-ed25519|PRIVATE|SHA256/);
  // From here on the new one alone.
  sshd.logins.length = 0;
  await it.restart();
  await online(it, id);
  expect(sshd.logins).toEqual(['publickey ok']);
});

test('one that is there takes the new key at once, and nothing of the old one is kept', async () => {
  await using it = await start();
  const { id, sshd } = await it.server();
  await online(it, id);
  const key = await ssh.makeKey();
  await it.member().changeKey(key);
  expect(await sshd.read(FILE)).toBe(`# mine\n${key.publicKey}\n`);
  expect(it.store.oldKeys(id)).toEqual([]);
});

test('two new keys and a restart of the relay while it is away: the key it has is the one that counts', async () => {
  await using it = await start();
  const { id, sshd } = await it.server();
  await online(it, id);
  await away(it, id, sshd);
  await it.member().changeKey(await ssh.makeKey());
  it.clock.now += DAY;
  const last = await ssh.makeKey();
  await it.member().changeKey(last);
  // The time counts from the key it has, not from the last change.
  expect(it.store.oldKey(id)?.until).toBe(it.clock.now + 29 * DAY);
  await it.restart();
  await sshd.listen(true);
  await settled(it, id);
  expect(await sshd.read(FILE)).toBe(`# mine\n${last.publicKey}\n`);
});

test('a key the member brought stays on the server, and its private half goes from the relay', async () => {
  const own = { ...(await ssh.makeKey()), source: 'brought' as const };
  await using it = await start(own);
  const { id, sshd } = await it.server();
  await online(it, id);
  await away(it, id, sshd);
  const key = await ssh.makeKey();
  await it.member().changeKey(key);
  await sshd.listen(true);
  await settled(it, id);
  expect(await sshd.read(FILE)).toBe(`# mine\n${own.publicKey}\n${key.publicKey}\n`);
  expect(it.store.oldKey(id)).toBeNull();
});

test('while the new key does not sign in the old one stays, there and here', async () => {
  await using it = await start();
  // It goes by another file than the one the key is put in.
  const { id, sshd } = await it.server({ readsKeys: false });
  sshd.accept.add(it.key.publicKey);
  await online(it, id);
  await away(it, id, sshd);
  const key = await ssh.makeKey();
  await it.member().changeKey(key);
  await sshd.listen(true);
  while (!it.logs.some((line) => line.includes('did not take'))) await Bun.sleep(5);
  await online(it, id);
  expect(await sshd.read(FILE)).toBe(`# mine\n${it.key.publicKey}\n${key.publicKey}\n`);
  expect(it.store.oldKey(id)?.privateKey).toBe(it.key.privateKey);
  expect(it.logs.join()).not.toMatch(/ssh-ed25519|PRIVATE|SHA256/);
  // Somebody puts that right there.
  sshd.accept.add(key.publicKey);
  sshd.cut();
  await settled(it, id);
  expect(await sshd.read(FILE)).toBe(`# mine\n${key.publicKey}\n`);
});

test('a server that is there and could not take the new key is not locked out after thirty days', async () => {
  await using it = await start();
  const { id, sshd } = await it.server();
  await online(it, id);
  // The file is locked by somebody, so nothing is written there.
  await sshd.write('bin/flock', '#!/bin/sh\nexit 1\n', 0o755);
  const key = await ssh.makeKey();
  await it.member().changeKey(key);
  expect(await sshd.read(FILE)).toBe(`# mine\n${it.key.publicKey}\n`);
  it.clock.now += 30 * DAY;
  it.member().sweep();
  await Bun.sleep(300);
  sshd.cut();
  await it.until(() => it.box(id).state !== 'online');
  await it.until(() => ['online', 'refused'].includes(it.box(id).state));
  expect(it.box(id).state).toBe('online');
  await sshd.write('bin/flock', '#!/bin/sh\nexit 0\n', 0o755);
  // By itself, on the connection it has.
  it.clock.now += DAY;
  it.member().sweep();
  await settled(it, id);
  expect(await sshd.read(FILE)).toBe(`# mine\n${key.publicKey}\n`);
});

test('back to one’s own key and on to another while a server is away: it still lets the relay in', async () => {
  const own = { ...(await ssh.makeKey()), source: 'brought' as const };
  await using it = await start(own);
  const { id, sshd } = await it.server();
  await online(it, id);
  await away(it, id, sshd);
  await it.member().changeKey(await ssh.makeKey());
  await it.member().changeKey(own);
  // What it has is the key of now, so none is kept to sign in with.
  expect(it.store.oldKey(id)).toBeNull();
  const key = await ssh.makeKey();
  await it.member().changeKey(key);
  await sshd.listen(true);
  await it.until(() => ['online', 'refused'].includes(it.box(id).state));
  expect(it.box(id).state).toBe('online');
  await settled(it, id);
  expect(await sshd.read(FILE)).toBe(`# mine\n${own.publicKey}\n${key.publicKey}\n`);
});

test('a relay that starts again knows each key that went to a server, and who leaves takes all along', async () => {
  await using it = await start();
  // It goes by another file than the one the keys are put in, so none of them ever works.
  const { id, sshd } = await it.server({ readsKeys: false });
  sshd.accept.add(it.key.publicKey);
  await online(it, id);
  const keys: KeyPair[] = [];
  const next = async (): Promise<void> => {
    keys.push(await ssh.makeKey());
    await it.member().changeKey(keys.at(-1) as KeyPair);
  };
  for (let made = 0; made < 6; made += 1) await next();
  const lines = () => keys.map(({ publicKey }) => `${publicKey}\n`).join('');
  expect(await sshd.read(FILE)).toBe(`# mine\n${it.key.publicKey}\n${lines()}`);
  await away(it, id, sshd);
  await it.restart();
  await next();
  await it.restart();
  await sshd.listen(true);
  await online(it, id);
  while (!(await sshd.read(FILE))?.endsWith(lines())) await Bun.sleep(5);
  await it.member().leave(4403, 'left');
  expect(await sshd.read(FILE)).toBe('# mine\n');
});

test('back to the key before while a server is taking it off: it has that one alone in the end', async () => {
  await using it = await start();
  const { id, sshd } = await it.server();
  await online(it, id);
  // Each command waits for the file. Of these the second, which takes the old key off, stands there
  // until it is let go, and the fourth as well.
  await sshd.write(
    'bin/flock',
    `#!/bin/sh
echo >>~/locks
n=$(wc -l <~/locks)
case $n in 2 | 4) echo >~/held$n; until [ -e ~/go$n ]; do sleep 0.01; done ;; esac
exec /usr/bin/flock "$@"
`,
    0o755,
  );
  const there = async (path: string): Promise<void> => {
    while ((await sshd.read(path)) === null) await Bun.sleep(5);
  };
  const away = it.member().changeKey(await ssh.makeKey());
  await there('held2');
  const back = it.member().changeKey(it.key);
  await Bun.sleep(500);
  await sshd.write('go2', '');
  await there('held4');
  await Bun.sleep(200);
  await sshd.write('go4', '');
  await Promise.all([away, back]);
  sshd.cut();
  await it.until(() => it.box(id).state !== 'online');
  await it.until(() => ['online', 'refused'].includes(it.box(id).state));
  expect(it.box(id).state).toBe('online');
  await settled(it, id);
  expect(await sshd.read(FILE)).toBe(`# mine\n${it.key.publicKey}\n`);
});

test('who leaves while a server is still being set up leaves no key there', async () => {
  await using it = await start();
  await using sshd = await startSshd({ readsKeys: true });
  await furnish(sshd);
  await sshd.write(FILE, `# mine\n${it.key.publicKey}\n`);
  // The first look at the machine stands at its disk, so it does not come to be online.
  await sshd.write('bin/timeout', '#!/bin/sh\nsleep 60\n', 0o755);
  const { id } = await it.server({}, 'one.example.com', sshd);
  await it.until(() => it.box(id).state === 'setup');
  await it.member().leave(4403, 'left');
  expect(await sshd.read(FILE)).toBe('# mine\n');
});

test('the old key deleted while the sign-in with it waits its turn lets nobody in', async () => {
  let wait: Promise<void> = Promise.resolve();
  let waits = 0;
  const pass: Gate['pass'] = async (_address, attempt) => {
    waits += 1;
    await wait;
    return attempt(() => undefined);
  };
  await using it = await start(undefined, () => ({ size: 0, pass }));
  const { id, sshd } = await it.server();
  await online(it, id);
  await away(it, id, sshd);
  await it.member().changeKey(await ssh.makeKey());
  const { promise, resolve: go } = Promise.withResolvers<void>();
  wait = promise;
  waits = 0;
  while (waits === 0) await Bun.sleep(1);
  sshd.logins.length = 0;
  await sshd.listen(true);
  it.member().forgetOldKeys();
  go();
  await it.until(() => ['online', 'refused'].includes(it.box(id).state));
  expect(it.box(id).state).toBe('refused');
  expect(sshd.logins).toEqual(['publickey no']);
});

test('one machine under two names: what the first visit did is no trouble for the second', async () => {
  await using it = await start();
  const one = await it.server();
  const two = await it.server({}, 'two.example.com', one.sshd);
  await online(it, one.id);
  await online(it, two.id);
  await one.sshd.listen(false);
  await it.until(() => [one, two].every(({ id }) => it.box(id).state === 'offline'));
  const key = await ssh.makeKey();
  await it.member().changeKey(key);
  await one.sshd.listen(true);
  await settled(it, one.id);
  await settled(it, two.id);
  expect(await one.sshd.read(FILE)).toBe(`# mine\n${key.publicKey}\n`);
});

test('the old key dropped by its member lets nobody in, and still leaves the server later', async () => {
  await using it = await start();
  const { id, sshd } = await it.server({ methods: ['publickey', 'password'], password: 'right' });
  await online(it, id);
  await away(it, id, sshd);
  const key = await ssh.makeKey();
  await it.member().changeKey(key);
  it.member().forgetOldKeys();
  expect(it.store.oldKey(id)).toBeNull();
  sshd.logins.length = 0;
  await sshd.listen(true);
  await it.until(() => it.box(id).state === 'refused');
  expect(sshd.logins).toEqual(['publickey no']);
  it.member().host(id).open({ password: 'right' });
  await settled(it, id);
  expect(await sshd.read(FILE)).toBe(`# mine\n${key.publicKey}\n`);
});
