import { expect, test } from 'bun:test';
import { allowHost } from '@ultimat3/testing';
import { Store } from './store/store';
import { vitals } from './testing/host';
import { HUB } from './testing/hub';
import { makeWorld, PASSWORD } from './testing/world';

const box = { host: '203.0.113.7', port: 22, user: 'root' };

test('a page of another origin gets no socket', async () => {
  await using world = await makeWorld();
  allowHost(world.url);
  const answer = await fetch(`http://${world.url}/ws`, {
    headers: { origin: 'https://evil.example.com', upgrade: 'websocket' },
  });
  expect(answer.status).toBe(403);
  expect((await fetch(`http://${world.url}/ws`, { headers: { origin: HUB } })).status).toBe(426);
  expect((await fetch(`http://${world.url}/nothing`)).status).toBe(404);
});

test('nothing is answered before hello, and a bad token closes the socket', async () => {
  await using world = await makeWorld();
  const early = await world.connect();
  expect((await early.refused('box.dirs', { box: 'x' })).code).toBe('bad_token');
  await early.until(() => early.closed !== null);
  expect(early.closed?.code).toBe(4401);

  const page = await world.connect();
  const token = await world.token(1, { aud: 'https://other.example.com' });
  const problem = await page.refused('hello', { protocol: 1, token });
  expect(problem.code).toBe('bad_token');
  expect(problem.fix).toContain('https://relay.example.com');
  await page.until(() => page.closed !== null);
});

test('a page or a relay that is too old is told which one', async () => {
  await using world = await makeWorld();
  const token = await world.token(1);
  const code = async (protocol: number) =>
    (await (await world.connect()).refused('hello', { protocol, token })).code;
  expect(await code(0)).toBe('old_page');
  expect(await code(2)).toBe('old_relay');
});

test('joining takes the password once; wrong ones get slower', async () => {
  await using world = await makeWorld();
  const token = await world.token(1);
  const refused = async (more: { readonly password?: string }) =>
    (await world.connect()).refused('hello', { protocol: 1, token, ...more });
  expect((await refused({})).code).toBe('not_member');
  for (let wrong = 0; wrong < 5; wrong += 1) {
    const problem = await refused({ password: 'guess' });
    expect(problem.message).toBe('This is not the password of the relay.');
  }
  const slowed = await refused({ password: PASSWORD });
  expect(slowed).toMatchObject({ code: 'bad_password', message: 'Too many wrong passwords.' });
  world.clock.now += 2_000;
  const page = await world.connect();
  const snapshot = await page.ask('hello', { protocol: 1, token, password: PASSWORD });
  expect(snapshot.me).toEqual({ uid: 'gh:1', login: 'user1', name: 'User 1', avatar: null });
  expect(snapshot.key).toEqual({
    publicKey: 'ssh-ed25519 key1',
    fingerprint: 'SHA256:1',
    source: 'made',
  });
  expect((await page.refused('hello', { protocol: 1, token })).code).toBe('invalid');

  const again = await world.connect();
  await again.ask('hello', { protocol: 1, token: await world.token(1, { login: 'renamed' }) });
  expect(world.store.members()).toEqual([
    { uid: 'gh:1', login: 'renamed', name: 'User 1', avatar: null },
  ]);
});

test('the address of a wrong password is the one the proxy saw, not what the client claims', async () => {
  await using world = await makeWorld();
  const from = (claimed: string) =>
    world.connect({ 'x-forwarded-for': `${claimed}, 198.51.100.4` });
  for (let user = 1; user <= 5; user += 1) {
    const page = await from(`192.0.2.${user}`);
    await page.refused('hello', { protocol: 1, token: await world.token(user), password: 'no' });
  }
  const sixth = await from('192.0.2.6');
  const hello = { protocol: 1, token: await world.token(6), password: PASSWORD };
  expect((await sixth.refused('hello', hello)).message).toBe('Too many wrong passwords.');
  const elsewhere = await world.connect({ 'x-forwarded-for': '198.51.100.9' });
  await elsewhere.ask('hello', hello);
});

test('two pages that join at once are one member', async () => {
  await using world = await makeWorld();
  const [a, b] = await Promise.all([world.page(1), world.page(1)]);
  const made = await a.ask('box.add', box);
  await b.until(() => b.of('box').length > 0);
  expect(b.of('box')[0]?.box.id).toBe(made.id);
});

test('what is no request closes the socket, what is not understood is refused', async () => {
  await using world = await makeWorld();
  const page = await world.page();
  expect((await page.refused('box.fly', {})).message).toBe('The relay does not know this request.');
  expect((await page.refused('box.add', { ...box, host: '-oProxyCommand=x' })).message).toContain(
    'not the address of a server',
  );
  expect((await page.refused('box.add', { ...box, port: 0 })).code).toBe('invalid');
  expect((await page.refused('session.open', { session: 7 })).message).toContain('session');
  page.raw('{ no json');
  await page.until(() => page.closed !== null);
  expect(page.closed?.code).toBe(4400);
});

test('a fault of the relay is told as one, and its reason stays in the log', async () => {
  await using world = await makeWorld();
  const page = await world.page();
  const { id } = await page.ask('box.add', box);
  world.ssh.at(id).dirs = async () => {
    throw new TypeError('secret detail');
  };
  const problem = await page.refused('box.dirs', { box: id });
  expect(problem).toEqual({ code: 'internal', message: 'The relay failed at this. Try again.' });
  expect(world.logs.join('\n')).toContain('secret detail');
});

test('boxes: added once, edited, moved, watched by any page, removed', async () => {
  await using world = await makeWorld();
  const [page, other] = [await world.page(), await world.page()];
  const a = await page.ask('box.add', { ...box, password: 'root pw' });
  const b = await page.ask('box.add', { ...box, port: 2222, name: 'second' });
  expect(world.ssh.at(a.id).calls).toEqual(['open {"password":"root pw"}']);
  expect((await page.refused('box.add', box)).code).toBe('exists');

  const edited = await page.ask('box.edit', { box: b.id, order: 0, limit: 4 });
  expect(edited).toMatchObject({ name: 'second', order: 0, limit: 4 });
  expect(
    world.store
      .of('gh:1')
      .boxes()
      .map(({ id }) => id),
  ).toEqual([b.id, a.id]);
  expect(other.of('box').at(-1)?.box).toMatchObject({ id: a.id, order: 1 });

  await page.ask('box.watch', { boxes: [a.id] });
  await other.ask('box.watch', { boxes: [a.id, b.id] });
  await page.ask('box.watch', { boxes: [] });
  expect(world.ssh.at(a.id).calls).not.toContain('watch false');
  other.socket.close();
  await Bun.sleep(20);
  expect(world.ssh.at(a.id).calls.at(-1)).toBe('watch false');

  world.ssh.at(a.id).events.vitals(vitals(world.clock.now));
  expect(await page.ask('box.history', { box: a.id })).toHaveLength(1);
  expect(await page.ask('box.history', { box: b.id })).toEqual([]);

  await page.ask('box.setup', { box: a.id });
  const accept = 'SHA256:abcABC123+/abc';
  await page.ask('box.reconnect', { box: a.id, password: 'new pw', accept });
  expect(world.ssh.at(a.id).calls.at(-1)).toBe(
    `open ${JSON.stringify({ password: 'new pw', accept })}`,
  );
  expect((await page.refused('box.reconnect', { box: a.id, accept: 'yes' })).code).toBe('invalid');
  await page.ask('box.reconnect', { box: a.id });
  expect(world.ssh.at(a.id).calls.at(-1)).toBe('open {}');
  await page.ask('box.dirs', { box: a.id });
  await page.ask('box.clone', { box: a.id, repo: 'acme/shop' });
  await page.ask('files.list', { box: a.id, dir: '/w' });
  await page.ask('files.changed', { box: a.id, dir: '/w' });
  const { stamp } = await page.ask('files.read', { box: a.id, path: '/w/a' });
  await page.ask('files.write', { box: a.id, path: '/w/a', text: 'secret words', stamp });
  expect(world.ssh.at(a.id).calls.slice(-4)).toEqual([
    'files.list "/w"',
    'files.changed "/w"',
    'files.read "/w/a"',
    'files.write "/w/a"',
  ]);
  expect(world.logs.join('\n')).not.toContain('secret words');
  const wrong = { box: a.id, path: '/w/a', text: '', stamp: 'none' };
  expect((await page.refused('files.write', wrong)).code).toBe('invalid');
  await page.ask('box.reclaim', { box: a.id });
  expect(await page.ask('box.clean', { box: a.id, ids: ['x'] })).toEqual({ freed: 7 });
  expect(await page.ask('box.github', { box: a.id })).toMatchObject({ code: 'AB-CD' });
  world.ssh.at(a.id).tell(1, 'working');
  await page.ask('box.remove', { box: a.id });
  expect(world.ssh.at(a.id).calls.at(-1)).toBe('close');
  expect(page.of('session.gone')).toHaveLength(1);
  expect(page.of('box.gone')).toEqual([{ t: 'box.gone', box: a.id }]);
  world.ssh.at(a.id).tell(2, 'working');
  world.ssh.at(a.id).events.vitals(vitals(1));
  world.ssh.at(a.id).events.box(world.ssh.at(a.id).box());
  world.ssh.at(a.id).events.sessionGone(`${a.id}.2`);
  expect((await page.refused('box.dirs', { box: a.id })).code).toBe('not_found');
  expect(page.pushes.at(-1)?.t).toBe('box.gone');
});

test('a session: started, followed, steered, closed', async () => {
  await using world = await makeWorld();
  const page = await world.page();
  const { id } = await page.ask('box.add', box);
  const host = world.ssh.at(id);
  const session = (await page.ask('session.start', { box: id, dir: '/w', kind: 'lol' })).id;
  host.early = 'first';
  page.order.length = 0;
  expect(await page.ask('session.open', { session })).toEqual({ from: 10, todo: [] });
  await page.until(() => page.of('events').length === 1);
  // The page learns where the stream starts before the stream does.
  expect(page.order).toEqual(['re', 'events']);
  await page.ask('session.open', { session, from: 5 });
  expect(host.follows.map((follow) => follow.closed)).toEqual([true, false]);
  await page.ask('session.leave', { session });
  expect(host.follows.every((follow) => follow.closed)).toBe(true);

  await page.ask('session.earlier', { session, before: 5 });
  await page.ask('session.say', { session, text: 'go on' });
  await page.ask('session.esc', { session });
  await page.ask('session.answer', { session, picks: [1] });
  await page.ask('session.reset', { session });
  await page.ask('session.resume', { session });
  await page.ask('session.seen', { session });
  await page.ask('session.open', { session });
  await page.ask('session.close', { session });
  expect(host.calls.slice(-9)).toEqual([
    `earlier "${session}" 5`,
    `say "${session}" "go on"`,
    `esc "${session}"`,
    `answer "${session}" [1]`,
    `reset "${session}"`,
    `resume "${session}"`,
    `seen "${session}"`,
    `follow "${session}" null`,
    `end "${session}"`,
  ]);
  expect(host.follows.at(-1)?.closed).toBe(true);
  const beside = { box: id, dir: '/w', kind: 'shell' as const, beside: 'other.1' };
  expect((await page.refused('session.start', beside)).code).toBe('not_found');
  const like = { box: id, dir: '/w', kind: 'shell' as const, like: 'other.1' };
  expect((await page.refused('session.start', like)).code).toBe('not_found');
});

test('a leave that overtakes its open wins', async () => {
  await using world = await makeWorld();
  const page = await world.page();
  const { id } = await page.ask('box.add', box);
  const host = world.ssh.at(id);
  const session = host.tell(1, 'working').id;
  const { promise, resolve } = Promise.withResolvers<void>();
  const follow = host.follow.bind(host);
  host.follow = async (...args) => {
    await promise;
    return follow(...args);
  };
  const opened = page.ask('session.open', { session });
  await page.ask('session.leave', { session });
  resolve();
  await opened;
  expect(host.follows[0]?.closed).toBe(true);
});

test('a terminal: bytes both ways, numbers of its own socket, an end', async () => {
  await using world = await makeWorld();
  const page = await world.page();
  const { id } = await page.ask('box.add', box);
  const host = world.ssh.at(id);
  const session = host.tell(1, 'idle', { kind: 'shell' }).id;
  host.early = 'hello ';
  await page.until(() => page.of('session').length === 1);
  page.order.length = 0;
  const { term } = await page.ask('term.open', { session, cols: 80, rows: 24 });
  const shell = host.terms[0];
  shell?.sink.data(new TextEncoder().encode('x'.repeat(1000)));
  await page.until(() => page.terms.get(term)?.length === 1006);
  expect(page.order).toEqual(['re', 'bytes', 'bytes']);
  page.type(term, 'ls\r');
  page.type(99, 'nobody');
  page.socket.send(new Uint8Array([1]));
  await page.ask('term.size', { term, cols: 100, rows: 30 });
  expect(shell?.typed).toEqual(['ls\r']);
  expect(host.calls.at(-1)).toBe('resize 100 30');
  await page.ask('term.seen', { term, bytes: 1006 });
  expect(host.calls.at(-1)).toBe('seen 1006');
  for (const bytes of [-1, 1.5, 2 ** 53, Number.NaN]) {
    expect((await page.refused('term.seen', { term, bytes })).code).toBe('invalid');
  }
  expect((await page.refused('term.seen', { term: 99, bytes: 1 })).code).toBe('not_found');
  expect(host.calls.at(-1)).toBe('seen 1006');
  const other = await world.page();
  expect((await other.refused('term.size', { term, cols: 1, rows: 1 })).code).toBe('not_found');
  shell?.sink.end({ why: { code: 'offline', message: 'gone' } });
  await page.until(() => page.of('term.end').length === 1);
  expect((await page.refused('term.close', { term })).code).toBe('not_found');

  const next = await page.ask('term.open', { session, cols: 80, rows: 24 });
  expect(next.term).not.toBe(term);
  await page.ask('term.close', { term: next.term });
  expect(host.terms[1]?.closed).toBe(true);
  await page.ask('term.open', { session, cols: 80, rows: 24 });
  page.socket.close();
  await other.ask('box.dirs', { box: id });
  await Bun.sleep(20);
  expect(host.terms[2]?.closed).toBe(true);
});

test('a push message goes out when nobody looks, once for each change', async () => {
  await using world = await makeWorld();
  const page = await world.page(1, { notify: 'notify-1' });
  const { id } = await page.ask('box.add', { ...box, name: 'shop' });
  const host = world.ssh.at(id);
  const session = host.tell(1, 'done').id; // the first word about it: nobody waited for this
  host.tell(1, 'working');
  const prs = [{ number: 1, state: 'open' }];
  host.tell(1, 'asking', { prs });
  host.tell(1, 'asking', { prs, tokens: 5 });
  host.tell(2, 'idle', { kind: 'shell' });
  host.tell(2, 'ended', { kind: 'shell' });
  expect(world.notices).toEqual([
    {
      token: 'notify-1',
      notice: {
        title: 'acme/shop: a question for you',
        body: 'shop · 1 pull request · 1 h 30 min',
        session,
      },
    },
  ]);
  host.tell(1, 'working');
  await page.ask('session.open', { session });
  host.tell(1, 'done');
  expect(world.notices).toHaveLength(1);

  await page.ask('session.leave', { session });
  world.notifies = 'refused';
  host.tell(1, 'blocked');
  await Bun.sleep(1);
  expect(world.store.of('gh:1').notifyToken()).toBeNull();
  host.tell(1, 'stopped');
  expect(world.notices).toHaveLength(2);
});

test('the sign-in is renewed, and a socket whose token ran out is closed', async () => {
  await using world = await makeWorld();
  const [page, late] = [await world.page(), await world.page()];
  const silent = await world.connect();
  world.clock.now += 11_000;
  world.relay.sweep();
  await silent.until(() => silent.closed !== null);
  world.clock.now += 50 * 60_000;
  await page.ask('renew', { token: await world.token(1) });
  world.clock.now += 15 * 60_000;
  world.relay.sweep();
  await late.until(() => late.closed !== null);
  expect(late.closed?.code).toBe(4401);
  await page.ask('provider.models', {});
  expect((await page.refused('renew', { token: await world.token(2) })).code).toBe('bad_token');
});

test('leaving deletes everything, and nothing of anybody else', async () => {
  await using world = await makeWorld();
  const [page, other] = [await world.page(1), await world.page(2)];
  const { id } = await page.ask('box.add', box);
  await page.ask('provider.set', { name: 'p', url: 'https://a.example.com', key: 'k-123456' });
  expect(await page.ask('leave', {})).toEqual([]);
  await page.until(() => page.closed !== null);
  expect(page.closed?.code).toBe(4403);
  await Bun.sleep(5);
  expect(world.ssh.at(id).calls.slice(-2)).toEqual(['distrust "ssh-ed25519 key1" true', 'close']);
  expect(world.store.of('gh:1').boxes()).toEqual([]);
  expect(world.store.of('gh:1').providers()).toEqual([]);
  expect(world.store.listed().map(({ login }) => login)).toEqual(['user2']);
  await other.ask('provider.models', {});
});

test('keys and defaults: a new key goes to the boxes first', async () => {
  await using world = await makeWorld();
  const page = await world.page();
  const [a, b] = [await page.ask('box.add', box), await page.ask('box.add', { ...box, port: 23 })];
  world.ssh.at(b.id).state = 'refused';
  const made = await page.ask('key.make', {});
  expect(made).toEqual({ publicKey: 'ssh-ed25519 key2', fingerprint: 'SHA256:2', source: 'made' });
  expect(world.ssh.at(a.id).calls.slice(-2)).toEqual([
    'trust "ssh-ed25519 key2"',
    'distrust "ssh-ed25519 key1" false',
  ]);
  // It cannot be told of the new key, so it is asked with it once.
  expect(world.ssh.at(b.id).calls).toEqual(['open null', 'open null']);
  expect((await page.refused('key.set', { privateKey: 'broken' })).code).toBe('invalid');
  world.ssh.at(a.id).trust = async () => {
    throw new TypeError('no room');
  };
  expect(await page.ask('key.set', { privateKey: 'mine' })).toMatchObject({ source: 'brought' });
  expect(world.logs.join()).toContain('no room');
  expect(world.ssh.at(a.id).env.key().privateKey).toBe('mine');
  // It has only the old key still: taking that away would lock the relay out.
  expect(world.ssh.at(a.id).calls.at(-1)).toBe('distrust "ssh-ed25519 key1" false');
  await page.ask('defaults.set', { model: 'p/m' });
  expect(world.ssh.at(a.id).env.defaults()).toEqual({ model: 'p/m' });
});

test('a key the member brought stays on the boxes when it is replaced, and when they leave', async () => {
  await using world = await makeWorld();
  const page = await world.page();
  const { id } = await page.ask('box.add', box);
  await page.ask('key.set', { privateKey: 'mine' });
  await page.ask('key.set', { privateKey: 'my other one' });
  await page.ask('leave', {});
  await page.until(() => page.closed !== null);
  expect(world.ssh.at(id).calls).toEqual([
    'open null',
    'trust "ssh-ed25519 key2"',
    'distrust "ssh-ed25519 key1" false',
    'trust "ssh-ed25519 key3"',
    'close',
  ]);
});

test('who leaves takes the key along, but a box that hangs or is off holds nobody up', async () => {
  await using world = await makeWorld();
  const page = await world.page();
  const [a, b] = [await page.ask('box.add', box), await page.ask('box.add', { ...box, port: 23 })];
  world.ssh.at(b.id).state = 'offline';
  world.ssh.at(a.id).distrust = async () => {
    throw new TypeError('read-only file system');
  };
  await page.ask('leave', {});
  await page.until(() => page.closed !== null);
  await Bun.sleep(5);
  expect(world.logs.join()).toContain('read-only file system');
  expect([a, b].map(({ id }) => world.ssh.at(id).calls)).toEqual([
    ['open null', 'close'],
    ['open null', 'close'],
  ]);
});

test('gh is signed in from another box of the same member', async () => {
  await using world = await makeWorld();
  const page = await world.page(1);
  const boxes = [];
  for (const port of [1, 2, 3]) boxes.push(await page.ask('box.add', { ...box, port }));
  const [a, b, c] = boxes.map(({ id }) => world.ssh.at(id));
  expect(await a?.env.githubToken()).toBeNull();
  if (b !== undefined) b.state = 'offline';
  if (c !== undefined) c.token = 'gho_1';
  expect(await a?.env.githubToken()).toBe('gho_1');
  const stranger = await world.page(2);
  const other = await stranger.ask('box.add', box);
  expect(await world.ssh.at(other.id).env.githubToken()).toBeNull();
});

test('a relay that starts again knows its members and their boxes', async () => {
  const store = Store.open(':memory:', 'a secret that is long enough for this');
  const me = { uid: 'gh:1', login: 'user1', name: 'User 1', avatar: null };
  const key = { publicKey: 'p', fingerprint: 'f', source: 'made' as const, privateKey: 's' };
  store.join(me, key, 1);
  store.of('gh:1').addBox({ id: 'b1', name: 'one', ...box, order: 0, limit: 2 });
  store.of('gh:1').setNotifyToken('n');
  store.of('gh:1').setState('b1', 'b1.1', 'working');
  await using world = await makeWorld({ store });
  world.ssh.at('b1').tell(1, 'done'); // it ended while the relay was away
  expect(world.notices).toHaveLength(1);
  const page = await world.connect();
  const snapshot = await page.ask('hello', { protocol: 1, token: await world.token(1) });
  expect(snapshot.boxes.map(({ id }) => id)).toEqual(['b1']);
  expect(snapshot.sessions.map(({ id }) => id)).toEqual(['b1.1']);
});

test('an upload needs the page of the hub, a good token, and a name', async () => {
  await using world = await makeWorld();
  allowHost(world.url);
  await world.page(1);
  const send = async (query: string, headers: Record<string, string>, method = 'POST') =>
    fetch(`http://${world.url}/upload?${query}`, { method, headers });
  const whole = 'session=x.1&name=a&size=1&at=0';
  const bearer = { origin: HUB, authorization: `Bearer ${await world.token(1)}` };
  expect((await send(whole, {})).status).toBe(403);
  expect((await send(whole, { ...bearer, origin: 'https://evil.example.com' })).status).toBe(403);
  expect((await send(whole, { origin: HUB })).status).toBe(401);
  expect((await send(whole, { origin: HUB, authorization: 'Bearer x' })).status).toBe(401);
  expect((await send('session=x.1&size=1&at=0', bearer)).status).toBe(400);
  expect((await send('session=x.1&name=a&at=0', bearer)).status).toBe(400);
  expect((await send(whole, bearer, 'PUT')).status).toBe(405);
  const preflight = await send(whole, { origin: HUB }, 'OPTIONS');
  expect(preflight.status).toBe(204);
  expect(preflight.headers.get('access-control-allow-origin')).toBe(HUB);
  expect(preflight.headers.get('access-control-allow-headers')).toContain('authorization');
});

test('health, readiness, the front page, and a stop that closes every page', async () => {
  const world = await makeWorld();
  allowHost(world.url);
  const get = async (path: string) => fetch(`http://${world.url}${path}`);
  expect((await get('/healthz')).status).toBe(200);
  expect((await get('/readyz')).status).toBe(200);
  const front = await (await get('/')).text();
  expect(front).toContain('relay.example.com');
  expect(front).toContain(`href="${HUB}"`);
  const page = await world.page();
  const { id } = await page.ask('box.add', box);
  await world.relay.stop();
  await page.until(() => page.closed !== null);
  expect(page.closed?.code).toBe(1001);
  expect(world.ssh.at(id).calls.at(-1)).toBe('close');
});
