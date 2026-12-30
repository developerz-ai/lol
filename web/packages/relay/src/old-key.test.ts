// What a page is told of the key before the member's own of now, and how long the relay has it.
import { expect, test } from 'bun:test';
import { rmSync } from 'node:fs';
import { tmpdir } from 'node:os';
import { join } from 'node:path';
import type { Snapshot } from '@web/protocol';
import { Store } from './store/store';
import type { FakeHost } from './testing/host';
import { makeWorld, type TestPage, type World } from './testing/world';

const HOUR = 60 * 60_000;
const DAY = 24 * HOUR;
const add = (page: TestPage, port: number, name = `box-${port}`) =>
  page.ask('box.add', { host: '203.0.113.7', port, user: 'root', name });
/** What a page that is opened now is told. */
const boxes = async (world: World): Promise<Snapshot['boxes']> => {
  const page = await world.connect();
  return (await page.ask('hello', { protocol: 1, token: await world.token(1) })).boxes;
};
/** The servers that wait for the new key. */
const waiting = async (world: World): Promise<readonly string[]> =>
  (await boxes(world)).filter((box) => box.oldKeyUntil !== undefined).map(({ name }) => name);

test('the servers that have yet to take a new key are told, until each has', async () => {
  await using world = await makeWorld();
  const page = await world.page();
  const [here, gone] = [await add(page, 1), await add(page, 2)];
  const server = world.ssh.at(gone.id);
  server.state = 'offline';
  await page.ask('key.make', {});
  expect(await waiting(world)).toEqual(['box-2']);
  const last = (id: string) => page.of('box').findLast(({ box }) => box.id === id)?.box;
  expect(last(here.id)?.oldKeyUntil).toBeUndefined();
  expect(last(gone.id)?.oldKeyUntil).toBe(world.clock.now + 30 * DAY);
  expect(server.env.oldKey()).toBe('private 1');
  expect(world.ssh.at(here.id).env.oldKey()).toBeNull();

  server.state = 'online';
  server.events.signedIn();
  await page.until(() => last(gone.id)?.oldKeyUntil === undefined);
  expect(server.calls.slice(-2)).toEqual([
    'trust "ssh-ed25519 key2"',
    'distrust "ssh-ed25519 key1" false',
  ]);
  while (world.store.of('gh:1').oldKeys(gone.id).length > 0) await Bun.sleep(1);
  // Nothing is left to do at the next connection.
  const asked = server.calls.length;
  server.events.signedIn();
  expect(server.calls.length).toBe(asked);
});

test('the old key goes when its member says so, and by itself after thirty days', async () => {
  await using world = await makeWorld();
  const page = await world.page();
  const { id } = await add(page, 1);
  const server = world.ssh.at(id);
  server.state = 'offline';
  await page.ask('key.make', {});
  page.pushes.length = 0;
  expect(await page.ask('key.forget', {})).toBeNull();
  expect(server.env.oldKey()).toBeNull();
  expect(server.calls.at(-1)).toBe('forgetOldKey');
  await page.until(() => page.of('box').length > 0);
  expect(page.of('box')[0]?.box.oldKeyUntil).toBeUndefined();

  await page.ask('key.make', {});
  world.clock.now += 30 * DAY - 1;
  world.relay.sweep();
  expect(server.env.oldKey()).toBe('private 2');
  server.calls.length = 0;
  world.clock.now += 1;
  world.relay.sweep();
  expect(server.env.oldKey()).toBeNull();
  expect(server.calls).toEqual(['forgetOldKey']);
  // Whichever way the relay gets in again, it takes both off there.
  server.state = 'online';
  server.events.signedIn();
  while (world.store.of('gh:1').oldKeys(id).length > 0) await Bun.sleep(1);
  expect(server.calls.slice(-2)).toEqual([
    'distrust "ssh-ed25519 key1" false',
    'distrust "ssh-ed25519 key2" false',
  ]);
});

test('a server that never let the relay in does not wait, one that shows another host key does', async () => {
  await using world = await makeWorld();
  const page = await world.page();
  const [never, other] = [await add(page, 1), await add(page, 2)];
  Object.assign(world.ssh.at(never.id), {
    state: 'refused',
    why: { code: 'bad_box_password', message: 'The server does not accept this password.' },
  });
  Object.assign(world.ssh.at(other.id), {
    state: 'refused',
    why: { code: 'host_key_changed', message: 'This is not the server it was.' },
  });
  await page.ask('key.make', {});
  expect(await waiting(world)).toEqual(['box-2']);
});

test('a new key that does not sign in leaves the old one where it is, and says no key in the log', async () => {
  await using world = await makeWorld();
  const page = await world.page();
  const { id } = await add(page, 1);
  const server = world.ssh.at(id);
  server.knowsKey = false;
  await page.ask('key.make', {});
  expect(server.calls.at(-1)).toBe('trust "ssh-ed25519 key2"');
  expect(await waiting(world)).toEqual(['box-1']);
  expect(world.logs.join()).toContain('a box did not take a key');
  expect(world.logs.join()).not.toMatch(/ssh-ed25519|private|SHA256/);
});

test('a server that is there is asked every hour, and keeps the old key until it takes the new one', async () => {
  await using world = await makeWorld();
  const page = await world.page();
  const { id } = await add(page, 1);
  const server = world.ssh.at(id);
  server.knowsKey = false;
  await page.ask('key.make', {});
  const asked = () => server.calls.filter((call) => call.startsWith('trust')).length;
  const sweep = async (millis: number): Promise<void> => {
    world.clock.now += millis;
    world.relay.sweep();
    await Bun.sleep(5);
  };
  expect(asked()).toBe(1);
  await sweep(HOUR - 1);
  expect(asked()).toBe(1);
  await sweep(1);
  expect(asked()).toBe(2);
  await page.until(() => page.of('box').at(-1)?.box.oldKeyUntil === world.clock.now + 30 * DAY);
  // Its days count from when the relay was in there last, and the log says one thing once.
  await sweep(40 * DAY);
  expect(server.env.oldKey()).toBe('private 1');
  expect(world.logs.filter((line) => line.includes('did not take a key'))).toHaveLength(1);

  server.state = 'offline';
  await sweep(30 * DAY - 1);
  expect(server.env.oldKey()).toBe('private 1');
  await sweep(1);
  expect(server.env.oldKey()).toBeNull();
  expect(asked()).toBe(3);

  server.knowsKey = true;
  server.state = 'online';
  await sweep(0);
  expect(server.calls.at(-1)).toBe('distrust "ssh-ed25519 key1" false');
});

test('one that comes at the end of its thirty days has them anew, one that is asked for has not', async () => {
  await using world = await makeWorld();
  const page = await world.page();
  const { id } = await add(page, 1);
  const server = world.ssh.at(id);
  server.state = 'offline';
  await page.ask('key.make', {});
  server.knowsKey = false;
  world.clock.now += 31 * DAY;
  // Nobody knows yet whether it is there.
  server.state = 'connecting';
  world.relay.sweep();
  expect(server.env.oldKey()).toBe('private 1');
  expect((await boxes(world))[0]?.oldKeyUntil).toBe(world.clock.now - DAY);
  server.events.signedIn();
  await Bun.sleep(5);
  server.state = 'offline';
  world.relay.sweep();
  expect((await boxes(world))[0]?.oldKeyUntil).toBe(world.clock.now + 30 * DAY);
});

test('every key that went to a server is known until it is off there, however many', async () => {
  await using world = await makeWorld();
  const page = await world.page();
  const { id } = await add(page, 1);
  const server = world.ssh.at(id);
  server.knowsKey = false;
  for (let made = 0; made < 8; made += 1) await page.ask('key.make', {});
  // The ninth is there as well. Those after it never go there: a few of them are enough.
  server.state = 'offline';
  for (let made = 0; made < 8; made += 1) await page.ask('key.make', {});
  const there = server.calls
    .filter((call) => call.startsWith('trust'))
    .map((call) => call.slice(6));
  expect(there).toHaveLength(8);
  expect(world.store.of('gh:1').oldKeys(id)).toHaveLength(9);

  server.knowsKey = true;
  server.state = 'online';
  server.events.signedIn();
  while (world.store.of('gh:1').oldKeys(id).length > 0) await Bun.sleep(1);
  for (const key of ['"ssh-ed25519 key1"', ...there]) {
    expect(server.calls).toContain(`distrust ${key} false`);
  }
  // Who leaves then has one key there.
  await page.ask('leave', {});
  await page.until(() => page.closed !== null);
  expect(server.calls.filter((call) => /^distrust .* true$/.test(call))).toHaveLength(1);
});

test('a server that takes the new key at once is not named as one that waits', async () => {
  await using world = await makeWorld();
  const page = await world.page();
  const { id } = await add(page, 1);
  const { prove } = world.ssh.at(id);
  world.ssh.at(id).prove = async () => {
    world.clock.now += 1;
    await prove.call(world.ssh.at(id));
  };
  page.pushes.length = 0;
  await page.ask('key.make', {});
  expect(page.of('box').length).toBeGreaterThan(0);
  expect(page.of('box').filter(({ box }) => box.oldKeyUntil !== undefined)).toEqual([]);
});

test('back and forth while a server takes a key: what it proved then says nothing of now', async () => {
  await using world = await makeWorld();
  const page = await world.page();
  const { id } = await add(page, 1);
  const server = world.ssh.at(id);
  const proven = Promise.withResolvers<void>();
  const asked = Promise.withResolvers<void>();
  const { prove } = server;
  server.prove = () => {
    server.prove = prove;
    server.knowsKey = false;
    asked.resolve();
    return proven.promise;
  };
  const mine = page.ask('key.set', { privateKey: 'mine' });
  await asked.promise;
  const other = page.ask('key.set', { privateKey: 'my other one' });
  while (server.env.key().privateKey !== 'my other one') await Bun.sleep(1);
  const again = page.ask('key.set', { privateKey: 'mine' });
  while (server.env.key().privateKey !== 'mine') await Bun.sleep(1);
  proven.resolve();
  await Promise.all([mine, other, again]);
  expect(server.env.oldKey()).toBe('private 1');
  expect(server.calls.join()).not.toContain('distrust');
});

test('a server that hangs has one more key to wait for, however many are made meanwhile', async () => {
  await using world = await makeWorld();
  const page = await world.page();
  const { id } = await add(page, 1);
  const server = world.ssh.at(id);
  const trusted = Promise.withResolvers<void>();
  const { trust } = server;
  server.knowsKey = false;
  server.trust = async (key) => {
    await trust.call(server, key);
    await trusted.promise;
  };
  const made = Array.from({ length: 10 }, () => page.ask('key.make', {}));
  while (server.env.key().publicKey !== 'ssh-ed25519 key11') await Bun.sleep(1);
  trusted.resolve();
  await Promise.all(made);
  expect(server.calls.filter((call) => call.startsWith('trust'))).toEqual([
    'trust "ssh-ed25519 key2"',
    'trust "ssh-ed25519 key11"',
  ]);
});

test('who leaves while a server takes a key does not wait for it, and is told who may have one still', async () => {
  await using world = await makeWorld();
  const page = await world.page();
  const { id } = await add(page, 1);
  const server = world.ssh.at(id);
  server.state = 'setup';
  const asked = Promise.withResolvers<void>();
  server.trust = () => {
    asked.resolve();
    return new Promise(() => undefined);
  };
  void page.ask('key.make', {}).catch(() => undefined);
  await asked.promise;
  const { distrust } = server;
  server.distrust = async (key, how) => {
    await Bun.sleep(20);
    if (key.endsWith('key1')) throw new TypeError('no room');
    await distrust.call(server, key, how);
  };
  const other = await world.page();
  // The page that asked hears it before it is closed, the others are closed at once.
  const said = other.ask('leave', {});
  void other.ask('leave', {}); // it is one goodbye, and the first to ask is not cut short by it
  const at = { host: '203.0.113.7', port: 1, user: 'root' };
  expect(await said).toEqual([{ name: 'box-1', ...at, keys: ['ssh-ed25519 key1'] }]);
  await Promise.all([page, other].map((each) => each.until(() => each.closed !== null)));
  expect([page.closed?.code, other.closed?.code]).toEqual([4403, 4403]);
  expect(server.calls.slice(-2)).toEqual(['distrust "ssh-ed25519 key2" true', 'close']);
  expect(world.logs.join()).toContain('a key of this relay on box-1');
  expect(world.store.has('gh:1')).toBe(false);
});

test('new keys without end for a server that takes none are refused, with its name', async () => {
  await using world = await makeWorld();
  const page = await world.page();
  const { id } = await add(page, 1);
  const server = world.ssh.at(id);
  server.knowsKey = false;
  for (let made = 0; made < 50; made += 1) await page.ask('key.make', {});
  const { code, message } = await page.refused('key.make', {});
  expect([code, message]).toEqual(['too_many', 'box-1 has not taken your last 50 keys.']);
  expect(world.store.of('gh:1').oldKeys(id)).toHaveLength(50);
  await page.ask('box.remove', { box: id });
  await page.ask('key.make', {});
});

test('who leaves takes the keys before theirs along as well, also when an operator took them out', async () => {
  const path = join(tmpdir(), `lol-old-key-${crypto.randomUUID()}.db`);
  const secret = 'a secret that is long enough for this';
  await using world = await makeWorld({ store: Store.open(path, secret) });
  using files = new DisposableStack();
  files.defer(() => {
    for (const end of ['', '-wal', '-shm']) rmSync(`${path}${end}`, { force: true });
  });
  const pages = [await world.page(1), await world.page(2)];
  const servers: FakeHost[] = [];
  for (const page of pages) {
    const server = world.ssh.at((await add(page, 1)).id);
    server.knowsKey = false;
    await page.ask('key.make', {});
    // Their own key stays: it may be their only way in.
    await page.ask('key.set', { privateKey: 'mine' });
    servers.push(server);
  }
  const off = (at: number) =>
    servers[at]?.calls.filter((call) => /^(?:distrust|close)/.test(call)).sort();
  await pages[0]?.ask('leave', {});
  await pages[0]?.until(() => pages[0]?.closed !== null);
  expect(off(0)).toEqual([
    'close',
    'distrust "ssh-ed25519 key1" true',
    'distrust "ssh-ed25519 key3" true',
  ]);
  const operator = Store.open(path, secret);
  operator.leave('gh:2');
  operator.close();
  world.relay.look();
  await pages[1]?.until(() => pages[1]?.closed !== null);
  await Bun.sleep(5);
  expect(off(1)).toEqual([
    'close',
    'distrust "ssh-ed25519 key2" true',
    'distrust "ssh-ed25519 key5" true',
  ]);
});

test('a key that is replaced while a server takes it does not count as taken', async () => {
  await using world = await makeWorld();
  const page = await world.page();
  const { id } = await add(page, 1);
  const server = world.ssh.at(id);
  server.state = 'offline';
  await page.ask('key.make', {});
  server.state = 'online';
  const proven = Promise.withResolvers<void>();
  const asked = Promise.withResolvers<void>();
  const { prove } = server;
  server.prove = () => {
    server.prove = prove;
    asked.resolve();
    return proven.promise;
  };
  server.events.signedIn();
  await asked.promise;
  // Its connection goes, so it hears nothing of the next one.
  server.state = 'offline';
  await page.ask('key.make', {});
  proven.resolve();
  await Bun.sleep(5);
  expect(server.env.oldKey()).toBe('private 1');
  expect(server.calls.join()).not.toContain('distrust');
});

test('a server that has the new key and still lists the old one is asked with the new one', async () => {
  await using world = await makeWorld();
  const page = await world.page();
  const { id } = await add(page, 1);
  const server = world.ssh.at(id);
  const { distrust } = server;
  server.distrust = () => Promise.reject(new TypeError('read-only file system'));
  await page.ask('key.make', {});
  expect(await waiting(world)).toEqual([]);
  // Then it is away for the next one: what it has by now is the second.
  server.state = 'offline';
  await page.ask('key.make', {});
  expect(server.env.oldKey()).toBe('private 2');
  server.state = 'online';
  server.distrust = distrust;
  server.events.signedIn();
  while (world.store.of('gh:1').oldKeys(id).length > 0) await Bun.sleep(1);
  expect(server.calls.slice(-2)).toEqual([
    'distrust "ssh-ed25519 key1" false',
    'distrust "ssh-ed25519 key2" false',
  ]);
});

test('a server that is removed takes its old key along', async () => {
  await using world = await makeWorld();
  const page = await world.page();
  const { id } = await add(page, 1);
  world.ssh.at(id).state = 'offline';
  await page.ask('key.make', {});
  await page.ask('box.remove', { box: id });
  page.pushes.length = 0;
  world.ssh.at(id).events.signedIn();
  await page.ask('key.forget', {});
  expect(world.store.of('gh:1').oldKeys(id)).toEqual([]);
  expect(page.pushes).toEqual([]);
});

test('new keys without end keep one old key for a server, and a few lines to take off', async () => {
  await using world = await makeWorld();
  const page = await world.page();
  const { id } = await add(page, 1);
  const server = world.ssh.at(id);
  server.state = 'offline';
  for (let made = 0; made < 12; made += 1) await page.ask('key.make', {});
  expect(server.env.oldKey()).toBe('private 1');
  expect(world.store.of('gh:1').oldKeys(id)).toHaveLength(5);
  // The one it has is the member's again: that is no old key any more.
  await page.ask('key.set', { privateKey: 'mine' });
  await page.ask('key.forget', {});
  await page.ask('key.make', {});
  expect(server.env.oldKey()).toBe('mine');
  await page.ask('key.set', { privateKey: 'mine' });
  expect(world.store.of('gh:1').oldKeys(id)).not.toContain(server.env.key().publicKey);
});
