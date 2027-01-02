import { afterAll, expect, test } from 'bun:test';
import { existsSync, mkdtempSync, rmSync, statSync } from 'node:fs';
import { tmpdir } from 'node:os';
import { join } from 'node:path';
import { allowHost } from '@ultimat3/testing';
import { runCommand } from './commands';
import { HUB } from './testing/hub';
import { makeWorld, PASSWORD, type World, type WorldOptions } from './testing/world';

const home = mkdtempSync(join(tmpdir(), 'relay-console-'));
afterAll(() => rmSync(home, { recursive: true }));

const make = async (options: WorldOptions = {}) => {
  const path = join(mkdtempSync(join(home, 'w')), 'console', 'socket');
  const world = await makeWorld({ ...options, console: path });
  allowHost('relay');
  /** `relay setup`, as it is run beside the relay. */
  const setup = async (who: string, document: unknown) => {
    const said: string[] = [];
    const code = await runCommand(['setup', who], {
      env: {},
      fetch,
      out: (line) => said.push(line),
      err: (line) => said.push(line),
      joinFile: '',
      whyFile: '',
      console: path,
      stdin: async () => (typeof document === 'string' ? document : JSON.stringify(document)),
    });
    return { code, said };
  };
  return { world, setup, path };
};

const FULL = {
  key: 'the key of ann',
  providers: [
    { kind: 'openrouter', key: 'or-secret' },
    { kind: 'router', name: 'work', url: 'https://router.example.com', key: 'mar-secret' },
  ],
  model: 'work/m1',
  boxes: [
    { host: '203.0.113.7', name: 'box-1' },
    { host: '203.0.113.8', user: 'dev', port: 2222 },
  ],
};

const hosts = (world: World, uid: string) =>
  world.store
    .of(uid)
    .boxes()
    .map(({ name, host, port, user }) => `${name} ${user}@${host}:${port}`);

test('while an update may be taken back nothing is set up, and why is said', async () => {
  const { world, setup } = await make({ isOnTrial: () => true });
  await using _ = world;
  const { code, said } = await setup('ann', FULL);
  expect([code, said.length]).toEqual([1, 1]);
  expect(said[0]).toStartWith('nothing was set up: an update may still be taken back');
  expect(world.store.listed()).toEqual([]);
});

test('a member gets key, providers, model and servers, and an open page sees them come', async () => {
  const { world, setup } = await make();
  await using _ = world;
  const [ann, bob] = [await world.page(1), await world.page(2)];
  await bob.ask('box.add', { host: '203.0.113.7', port: 22, user: 'root' });
  const theirs = JSON.stringify([world.store.of('gh:2').key(), hosts(world, 'gh:2')]);

  const { code, said } = await setup('@User1', FULL);
  expect(said).toEqual([
    expect.stringMatching(/^key {2}SHA256:\d+$/),
    'openrouter  1 models',
    'work  1 models',
    'model  work/m1',
    'box-1  online',
    '203.0.113.8  online',
  ]);
  expect(code).toBe(0);
  expect(said.join() + world.logs.join()).not.toMatch(/secret|the key of ann/);
  const mine = world.store.of('gh:1');
  expect(mine.key()).toMatchObject({ source: 'brought', privateKey: 'the key of ann' });
  expect(mine.providers().map(({ name, key }) => [name, key])).toEqual([
    ['openrouter', 'or-secret'],
    ['work', 'mar-secret'],
  ]);
  expect(mine.model()).toBe('work/m1');
  expect(hosts(world, 'gh:1')).toEqual([
    'box-1 root@203.0.113.7:22',
    '203.0.113.8 dev@203.0.113.8:2222',
  ]);
  await ann.until(() => ann.of('box').length >= 2 && ann.of('provider').length >= 2);

  expect(JSON.stringify([world.store.of('gh:2').key(), hosts(world, 'gh:2')])).toBe(theirs);
  expect(world.store.of('gh:2').providers()).toEqual([]);
  expect(bob.of('provider')).toEqual([]);
});

test('again brings up to date and doubles nothing; what is not named stays', async () => {
  const { world, setup } = await make();
  await using _ = world;
  await world.page(1);
  await setup('gh:1', FULL);
  const before = JSON.stringify([world.store.of('gh:1').key(), hosts(world, 'gh:1')]);
  const again = await setup('gh:1', FULL);
  expect(again.code).toBe(0);
  expect(again.said[0]).toEndWith('as before');
  expect(JSON.stringify([world.store.of('gh:1').key(), hosts(world, 'gh:1')])).toBe(before);
  expect(world.store.of('gh:1').providers()).toHaveLength(2);

  const [host] = world.ssh.hosts;
  if (host === undefined) return expect.unreachable();
  host.state = 'refused';
  const more = { boxes: [{ host: '203.0.113.7', name: 'eu-1' }, { host: '203.0.113.9' }] };
  host.open = () => {
    host.state = 'online';
  };
  expect(await setup('gh:1', more)).toEqual({
    code: 0,
    said: ['eu-1  online', '203.0.113.9  online'],
  });
  expect(hosts(world, 'gh:1')).toEqual([
    'eu-1 root@203.0.113.7:22',
    '203.0.113.8 dev@203.0.113.8:2222',
    '203.0.113.9 root@203.0.113.9:22',
  ]);
  expect(world.store.of('gh:1').providers()).toHaveLength(2);
  expect(world.store.of('gh:1').model()).toBe('work/m1');
  // Another port with the same user is another server; the key was theirs and is taken off nowhere.
  await setup('gh:1', { key: 'another', boxes: [{ host: '203.0.113.9', port: 2201 }] });
  expect(hosts(world, 'gh:1')).toHaveLength(4);
  expect(world.ssh.hosts.flatMap(({ calls }) => calls).join()).not.toContain(
    'distrust "ssh-ed25519 key2"',
  );
});

test('what is refused says why, and the rest is done', async () => {
  const { world, setup } = await make({
    fetch: async (_url, init) =>
      JSON.stringify(init.headers).includes('bad-secret')
        ? new Response(null, { status: 401 })
        : Response.json({ data: [{ id: 'm1' }] }),
  });
  await using _ = world;
  await world.page(1);
  const made = world.store.of('gh:1').key();
  const { code, said } = await setup('user1', {
    key: 'broken',
    providers: [{ name: 'a', url: 'https://a.example.com', key: 'bad-secret' }, { url: 7 }],
    boxes: [{ host: '-oProxyCommand=x' }, { host: '203.0.113.7' }],
    model: 'a/m1',
  });
  expect(said).toEqual([
    'key  This is not a private key.',
    'a  a.example.com does not take this key. Copy the key again.',
    expect.stringMatching(/^a provider {2}provider\.set name/),
    'model  a/m1',
    '-oProxyCommand=x  This is not the address of a server. It looks like 203.0.113.7 or box.example.com.',
    '203.0.113.7  online',
  ]);
  expect(code).toBe(1);
  expect(world.store.of('gh:1').key()).toEqual(made);
  expect(hosts(world, 'gh:1')).toEqual(['203.0.113.7 root@203.0.113.7:22']);
});

test('a server that does not come is told with its reason, after a minute at most', async () => {
  const { world, setup } = await make();
  await using _ = world;
  await world.page(1);
  await setup('gh:1', { boxes: ['7', '8', '9'].map((n) => ({ host: `203.0.113.${n}`, name: n })) });
  const why = { code: 'x', message: 'It does not\u001b[31m answer.', fix: 'Look at it.' };
  for (const [at, state] of (['offline', 'refused', 'setup'] as const).entries()) {
    const host = world.ssh.hosts[at];
    if (host === undefined) return expect.unreachable();
    const box = host.box.bind(host);
    host.box = () => ({ ...box(), state, ...(state === 'setup' ? {} : { why }) });
  }
  const { code, said } = await setup('gh:1', {
    boxes: ['7', '8', '9'].map((n) => ({ host: `203.0.113.${n}` })),
  });
  expect(said).toEqual([
    // The relay's own for them: it has to get onto their servers.
    `key  ${world.store.of('gh:1').key().publicKey}`,
    '8  It does not [31m answer. Look at it.',
    '7  It does not [31m answer. Look at it. The relay goes on trying.',
    '9  is being set up',
  ]);
  expect(code).toBe(1);
});

test('a new server waits for its member to say yes, and the key it shows is printed', async () => {
  const { world, setup } = await make();
  await using _ = world;
  await world.page(1);
  const boxes = [{ host: '203.0.113.7', name: 'box-1' }];
  await setup('gh:1', { boxes });
  const [host] = world.ssh.hosts;
  if (host === undefined) return expect.unreachable();
  host.state = 'refused';
  host.why = {
    ...{ code: 'host_key_changed', isFirst: true, seen: 'SHA256:abc', keyType: 'ED25519' },
    message: 'Nobody has said yet that this is your server.',
    fix: 'Say yes.',
  };
  const { code, said } = await setup('gh:1', { boxes });
  expect(said.at(-1)).toBe(
    'box-1  Nobody has said yet that this is your server. ED25519 key fingerprint is SHA256:abc. Say yes.',
  );
  expect(code).toBe(1);
  // Nobody says it in the place of its member.
  expect(host.calls.filter((call) => call.startsWith('open'))).toEqual(['open null', 'open null']);
});

test('somebody who has not joined finds all there, once they gave the password', async () => {
  const { world, setup } = await make();
  await using _ = world;
  expect(await setup('ann', FULL)).toEqual({
    code: 1,
    said: [expect.stringContaining('ann  is no member here. Name somebody who has not joined')],
  });
  expect(world.store.listed()).toEqual([]);
  // A login that was let go and taken by somebody else is here twice.
  await world.page(3);
  await world.page(4, { token: await world.token(4, { login: 'user3' }) });
  expect((await setup('user3', FULL)).said).toEqual([
    'user3  is the login of 2 members: gh:3, gh:4. Name one.',
  ]);
  for (const uid of ['gh:3', 'gh:4']) {
    expect(hosts(world, uid)).toEqual([]);
    world.store.leave(uid);
  }
  expect((await setup('gh:7', FULL)).code).toBe(0);
  expect((await setup('gh:7', FULL)).code).toBe(0);
  expect(world.store.listed()).toMatchObject([{ uid: 'gh:7', joinedAt: 0, boxes: 2 }]);

  const hello = { protocol: 1, token: await world.token(7) };
  expect((await (await world.connect()).refused('hello', hello)).code).toBe('not_member');
  const wrong = { ...hello, password: 'guess' };
  expect((await (await world.connect()).refused('hello', wrong)).code).toBe('bad_password');
  allowHost(world.url);
  const upload = await fetch(`http://${world.url}/upload?session=x.1&name=a&size=1&at=0`, {
    method: 'POST',
    headers: { origin: HUB, authorization: `Bearer ${hello.token}` },
    body: 'x',
  });
  expect(upload.status).toBe(403);

  const page = await world.connect();
  const snapshot = await page.ask('hello', { ...hello, password: PASSWORD });
  expect(snapshot.me.login).toBe('user7');
  expect(snapshot.key.source).toBe('brought');
  expect([snapshot.boxes.length, snapshot.providers.length, snapshot.defaults.model]).toEqual([
    2,
    2,
    'work/m1',
  ]);
  expect(world.store.listed()).toMatchObject([
    { uid: 'gh:7', login: 'user7', joinedAt: world.clock.now },
  ]);
  await (await world.connect()).ask('hello', hello); // from now on without the password
});

test('a document that is none changes nothing and quotes nothing', async () => {
  const { world, setup } = await make();
  await using _ = world;
  for (const [document, why] of [
    ['{"key": secret', 'What came on stdin is no JSON.'],
    ['', 'What came on stdin is no JSON.'],
    [['secret'], 'The document is one JSON object.'],
    [{ box: [] }, '"box" is none of: key, providers, model, boxes.'],
    [{ boxes: ['secret'] }, '"boxes" is a list of objects.'],
  ] as const) {
    expect(await setup('gh:7', document)).toEqual({ code: 1, said: [`gh:7  ${why}`] });
  }
  expect(world.store.listed()).toEqual([]);
  const { said } = await setup('gh:7', { key: 5, model: ['secret'] });
  expect(said).toHaveLength(2);
  expect(said.join()).not.toContain('secret');
});

test('whoever stops listening ends it: what was not begun is not done, and the next is served', async () => {
  const held = Promise.withResolvers<void>();
  const { world, setup, path } = await make({
    fetch: async (url) => {
      if (url.includes('openrouter')) await held.promise;
      return Response.json({ data: [{ id: 'm1' }] });
    },
  });
  await using _ = world;
  await world.page(1);
  const mine = world.store.of('gh:1');
  const answer = await fetch('http://relay/?who=user1', {
    method: 'POST',
    unix: path,
    body: JSON.stringify(FULL),
  });
  const reader = answer.body?.getReader();
  expect(new TextDecoder().decode((await reader?.read())?.value)).toContain('key  SHA256');
  // It waits for the first provider now. The model and the servers come after those.
  await reader?.cancel();
  const next = { boxes: [{ host: '203.0.113.9' }] };
  expect((await setup('user1', next)).code).toBe(0);
  held.resolve();
  expect((await setup('user1', next)).code).toBe(0);
  expect([mine.model(), hosts(world, 'gh:1')]).toEqual([null, ['203.0.113.9 root@203.0.113.9:22']]);
});

test('it is heard on a file of the own user alone, and never through the port', async () => {
  const { world, setup, path } = await make();
  allowHost(world.url);
  for (const at of ['/', '/setup', '/console']) {
    const url = `http://${world.url}${at}?who=gh:7`;
    const answer = await fetch(url, { method: 'POST', body: '{}', headers: { origin: HUB } });
    expect(await answer.text()).not.toContain('gh:7');
  }
  expect(world.store.listed()).toEqual([]);
  expect(statSync(path).mode & 0o777).toBe(0o600);
  expect(statSync(join(path, '..')).mode & 0o777).toBe(0o700);
  await world.relay.stop();
  expect(existsSync(path)).toBe(false);
  expect(await setup('gh:7', {})).toEqual({
    code: 1,
    said: ['the relay does not answer: it is starting, stopping, or not running here'],
  });
});
