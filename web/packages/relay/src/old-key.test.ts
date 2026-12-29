// What a page is told of the key before the member's own of now, and how long the relay has it.
import { expect, test } from 'bun:test';
import type { Snapshot } from '@web/protocol';
import { makeWorld, type TestPage, type World } from './testing/world';

const DAY = 24 * 60 * 60_000;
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
  await page.until(() => page.of('box').length > 0);
  expect(page.of('box')[0]?.box.oldKeyUntil).toBeUndefined();

  await page.ask('key.make', {});
  world.clock.now += 30 * DAY - 1;
  world.relay.sweep();
  expect(server.env.oldKey()).toBe('private 2');
  world.clock.now += 1;
  world.relay.sweep();
  expect(server.env.oldKey()).toBeNull();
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
