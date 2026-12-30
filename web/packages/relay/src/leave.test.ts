// Who leaves a relay takes its keys off the servers, on real ones: also where one hangs, is full or
// is away. What is left over there is said, and never forgotten in silence.
import { afterAll, expect, setDefaultTimeout, test } from 'bun:test';
import { ssh } from './box';
import { type Gate, makeGate } from './box/ssh/gate';
import { furnish } from './box/testing/host';
import { closeLeft, startSshd } from './box/testing/sshd';
import { refuse } from './problem';
import { away, FILE, online, startReal } from './testing/real';
import { makeWorld } from './testing/world';

setDefaultTimeout(60_000);
afterAll(closeLeft);

/** The program `name` there stands still at its first call, or at every one, until `~/go` is there. */
const hangs = (name: string, calls: 'first' | 'all' = 'first') => `#!/bin/sh
if mkdir ~/held 2>/dev/null || ${calls === 'all'}; then until [ -e ~/go ]; do sleep 0.01; done; fi
exec /usr/bin/${name} "$@"
`;

test('a server that hangs in the middle of taking a new key: that is cut off, and all keys go at once', async () => {
  await using it = await startReal();
  const { id, sshd } = await it.server();
  await online(it, id);
  // Before it has the file for itself: whoever comes after it is not held up.
  await sshd.write('bin/flock', hangs('flock'), 0o755);
  const key = await ssh.makeKey();
  const changed = it.member().changeKey(key);
  while ((await sshd.shell('ls')).includes('held') === false) await Bun.sleep(5);
  const began = performance.now();
  expect(await it.member().leave(4403, 'left')).toEqual([]);
  expect(performance.now() - began).toBeLessThan(4000);
  expect(await sshd.read(FILE)).toBe('# mine\n');
  // It goes on over there by itself, and has nobody to write that key for any more.
  await sshd.write('go', '');
  await Bun.sleep(500);
  expect(await sshd.read(FILE)).toBe('# mine\n');
  await changed;
});

test('one that hangs with the file in its hand is named after five seconds, with every key', async () => {
  await using it = await startReal();
  const { id, sshd } = await it.server();
  await online(it, id);
  await sshd.write('bin/awk', hangs('awk'), 0o755);
  const key = await ssh.makeKey();
  const changed = it.member().changeKey(key);
  while ((await sshd.shell('ls')).includes('held') === false) await Bun.sleep(5);
  const began = performance.now();
  const kept = await it.member().leave(4403, 'left');
  expect(performance.now() - began).toBeLessThan(8000);
  expect(kept).toEqual([{ name: 'one.example.com', keys: [it.key.publicKey, key.publicKey] }]);
  expect(it.logs.at(-1)).toContain('one.example.com');
  expect(it.logs.join()).not.toMatch(/ssh-ed25519|PRIVATE|SHA256/);
  await sshd.write('go', '');
  await Bun.sleep(500);
  expect(await sshd.read(FILE)).not.toContain(key.publicKey);
  await changed;
});

test('one whose disk is full, one that is away and one that is well: the first two are named', async () => {
  await using it = await startReal();
  const [full, gone, well] = [
    await it.server({}, 'full.example.com'),
    await it.server({}, 'gone.example.com'),
    await it.server({}, 'well.example.com'),
  ];
  for (const { id } of [full, gone, well]) await online(it, id);
  await full.sshd.write(
    'bin/mv',
    "#!/bin/sh\necho 'mv: No space left on device' >&2\nexit 1\n",
    0o755,
  );
  await away(it, gone.id, gone.sshd);
  const was = await full.sshd.read(FILE);
  const began = performance.now();
  const kept = await it.member().leave(4403, 'left');
  expect(performance.now() - began).toBeLessThan(4000);
  expect(kept).toEqual([
    { name: 'full.example.com', keys: [it.key.publicKey] },
    { name: 'gone.example.com', keys: [it.key.publicKey] },
  ]);
  // Nothing of the file is lost there.
  expect(await full.sshd.read(FILE)).toBe(was);
  expect(await well.sshd.read(FILE)).toBe('# mine\n');
});

/** One that is being let in with its password. */
const letIn = async () => {
  const sshd = await startSshd({
    readsKeys: true,
    methods: ['publickey', 'password'],
    password: 'right',
  });
  await furnish(sshd);
  return sshd;
};
const box = { host: 'new.example.com', user: 'dev', password: 'right' };

test('one that is let in with its password just now: the key goes over that connection', async () => {
  await using it = await startReal();
  await using sshd = await letIn();
  // It was there from before.
  await sshd.write(FILE, `# mine\n${it.key.publicKey}\n`);
  await sshd.write('bin/flock', hangs('flock'), 0o755);
  it.member().addBox({ ...box, port: sshd.port });
  while ((await sshd.shell('ls')).includes('held') === false) await Bun.sleep(5);
  expect(await it.member().leave(4403, 'left')).toEqual([]);
  expect(await sshd.read(FILE)).toBe('# mine\n');
});

test('one that has the key and is yet to sign in with it for the first time is named', async () => {
  let passed = 0;
  const pass: Gate['pass'] = (_address, attempt) => {
    passed += 1;
    return passed === 1 ? attempt(() => undefined) : new Promise(() => undefined);
  };
  await using it = await startReal(undefined, () => ({ size: 0, pass }));
  await using sshd = await letIn();
  it.member().addBox({ ...box, port: sshd.port });
  while (passed < 2) await Bun.sleep(5);
  expect(await sshd.read(FILE)).toBe(`${it.key.publicKey}\n`);
  expect(await it.member().leave(4403, 'left')).toEqual([
    { name: 'new.example.com', keys: [it.key.publicKey] },
  ]);
});

test('one that is away is named: also where the key was put there by hand, and the relay never got in', async () => {
  await using it = await startReal();
  const { id, sshd } = await it.server();
  await online(it, id);
  await away(it, id, sshd);
  await using other = await letIn();
  const { id: asked } = it
    .member()
    .addBox({ host: 'hand.example.com', user: 'dev', port: other.port });
  await it.until(() => it.box(asked).why?.code === 'refused_key');
  // Then the page's command is run there, and the relay is not there to see it.
  await other.write(FILE, `${it.key.publicKey}\n`);
  await other.listen(false);
  await it.restart();
  const { id: never } = it
    .member()
    .addBox({ host: 'never.example.com', user: 'dev', port: other.port });
  await it.until(() => [id, asked, never].every((each) => it.box(each).state === 'offline'));
  const kept = await it.member().leave(4403, 'left');
  expect(kept.map(({ name }) => name)).toEqual([
    'one.example.com',
    'hand.example.com',
    'never.example.com',
  ]);
});

const made = ['made', 'brought'] as const;
test.each(made)('one still signing in during a slow goodbye gets no key: %s', async (source) => {
  const gate = makeGate();
  let turn = Promise.resolve();
  const pass: Gate['pass'] = async (address, attempt) => {
    await turn;
    return gate.pass(address, attempt);
  };
  await using it = await startReal(undefined, () => ({ size: 0, pass }));
  const { id, sshd } = await it.server();
  await online(it, id);
  await sshd.write('bin/flock', hangs('flock', 'all'), 0o755);
  if (source === 'brought') void it.member().changeKey({ ...(await ssh.makeKey()), source });
  await using other = await letIn();
  const { promise, resolve: go } = Promise.withResolvers<void>();
  turn = promise;
  it.member().addBox({ ...box, port: other.port });
  const left = it.member().leave(4403, 'left');
  while ((await sshd.shell('ls')).includes('held') === false) await Bun.sleep(5);
  go();
  await Bun.sleep(300);
  expect([other.logins, await other.read(FILE)]).toEqual([[], null]);
  await sshd.write('go', '');
  const named = source === 'made' ? [{ name: 'new.example.com', keys: [it.key.publicKey] }] : [];
  expect(await left).toEqual(named);
});

test('a key of one’s own is named nowhere, and a goodbye that is said twice is one', async () => {
  const own = { ...(await ssh.makeKey()), source: 'brought' as const };
  await using mine = await startReal(own);
  const first = await mine.server();
  await online(mine, first.id);
  await away(mine, first.id, first.sshd);
  const goodbye = mine.member().leave(4403, 'left');
  expect(mine.member().leave(4403, 'left')).toBe(goodbye);
  expect(await goodbye).toEqual([]);
});

test('a relay that is stopped finishes who is leaving first, and they hear where a key stays', async () => {
  const world = await makeWorld();
  const [page, other] = [await world.page(1), await world.page(2)];
  const { id, name } = await page.ask('box.add', { host: '203.0.113.7', port: 22, user: 'dev' });
  const asked = Promise.withResolvers<void>();
  const { promise: held, resolve: go } = Promise.withResolvers<void>();
  const server = world.ssh.at(id);
  const key = world.store.of('gh:1').key().publicKey;
  server.distrust = async () => {
    asked.resolve();
    await held;
    throw refuse('offline', 'not connected');
  };
  const answer = page.ask('leave', {});
  await asked.promise;
  const stopped = world.relay.stop();
  // Nobody begins it any more: it would not be finished.
  expect((await other.refused('leave', {})).code).toBe('offline');
  expect(world.store.has('gh:2')).toBe(true);
  expect(server.calls).not.toContain('close');
  go();
  expect(await answer).toEqual([{ name, keys: [key] }]);
  await stopped;
  await Promise.all([page, other].map((each) => each.until(() => each.closed !== null)));
  expect([page.closed?.code, other.closed?.code]).toEqual([4403, 1001]);
  expect(world.logs.join('\n')).toContain(`may still have a key of this relay on ${name}`);
});
