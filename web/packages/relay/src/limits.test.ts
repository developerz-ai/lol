// What one stranger, or one member, cannot take from everybody else.
import { expect, test } from 'bun:test';
import { allowHost } from '@ultimat3/testing';
import { HUB } from './testing/hub';
import { makeWorld, PASSWORD, type TestPage, type World } from './testing/world';

const box = { host: '203.0.113.7', port: 22, user: 'root' };

const closing = async (page: TestPage) => {
  await page.until(() => page.closed !== null);
  return page.closed?.code;
};

const from = (world: World, address: string) => world.connect({ 'x-forwarded-for': address });

/** What an address gets that asks for a socket. */
const door = async (world: World, address: string): Promise<number> => {
  allowHost(world.url);
  const headers = { origin: HUB, 'x-forwarded-for': address };
  return (await fetch(`http://${world.url}/ws`, { headers })).status;
};
const OPEN = 426; // it may connect, and this was no WebSocket
const SHUT = 429;

test('while an update may be taken back nobody gets in, and from then on everybody', async () => {
  let isOnTrial = true;
  await using world = await makeWorld({ isOnTrial: () => isOnTrial });
  expect(await door(world, '203.0.113.9')).toBe(503);
  // For relay.sh it is one that works.
  expect((await fetch(`http://${world.url}/healthz`)).status).toBe(200);
  isOnTrial = false;
  expect(await door(world, '203.0.113.9')).toBe(OPEN);
  await world.page();
});

test('nor does a file of a member, who has been one since before the update', async () => {
  let isOnTrial = false;
  await using world = await makeWorld({ isOnTrial: () => isOnTrial });
  allowHost(world.url);
  const page = await world.page(1);
  const { id } = await page.ask('box.add', box);
  const session = world.ssh.at(id).tell(1, 'idle').id;
  isOnTrial = true;
  const headers = { origin: HUB, authorization: `Bearer ${await world.token(1)}` };
  const send = (body: string | ReadableStream<Uint8Array>) =>
    fetch(`http://${world.url}/upload?session=${session}&name=a&size=2&at=0`, {
      ...{ method: 'POST', headers, body, signal: AbortSignal.timeout(3_000) },
    });
  let isRead = false;
  // Answered before there is anything of the file: this one never sends its second half.
  const half = new ReadableStream<Uint8Array>({
    pull(controller) {
      if (!isRead) controller.enqueue(new TextEncoder().encode('a'));
      isRead = true;
    },
  });
  const refused = await send(half);
  expect(refused.status).toBe(503);
  // Without words of its own, so that the page tries again; and it may read that.
  expect(await refused.text()).toBe('');
  expect(refused.headers.get('access-control-allow-origin')).toBe(HUB);
  expect(world.ssh.at(id).calls.some((call) => call.startsWith('upload'))).toBe(false);
  isOnTrial = false;
  expect((await send('ab')).status).toBe(200);
});

test('before hello a large frame closes the socket, whatever is in it', async () => {
  await using world = await makeWorld();
  const token = await world.token(1);
  const hello = { id: 1, t: 'hello', protocol: 1, token, password: PASSWORD };
  const large = await world.connect();
  large.raw({ ...hello, more: 'x'.repeat(32 * 1024) });
  expect(await closing(large)).toBe(4400);
  expect(large.order).toEqual([]);
  expect(world.store.members()).toEqual([]);

  const bytes = await world.connect();
  bytes.type(1, 'ls\r');
  expect(await closing(bytes)).toBe(4400);

  const page = await world.page();
  page.raw({ id: 7, t: 'session.say', session: 'x', text: 'x'.repeat(200 * 1024) });
  await page.until(() => page.order.length === 2); // a member's may be large
});

test('a socket gets one hello: a second frame, or a refusal, is its end', async () => {
  await using world = await makeWorld();
  const token = await world.token(1);
  const hasty = await world.connect();
  const right = { t: 'hello', protocol: 1, token: await world.token(2), password: PASSWORD };
  hasty.raw({ id: 1, ...right });
  hasty.raw({ id: 2, ...right });
  expect(await closing(hasty)).toBe(4400);
  for (const [input, code] of [
    [{ protocol: 1 }, 'invalid'],
    [{ protocol: 0, token }, 'old_page'],
    [{ protocol: 1, token }, 'not_member'],
    [{ protocol: 1, token, password: 'guess' }, 'bad_password'],
  ] as const) {
    const page = await world.connect();
    expect((await page.refused('hello', input)).code).toBe(code);
    expect(await closing(page)).toBe(4400);
  }
});

test('an address that sends noise waits, and nobody else does', async () => {
  await using world = await makeWorld();
  const shout = async (address: string) => {
    const page = await from(world, address);
    page.raw('{ no json');
    await closing(page);
  };
  for (let times = 0; times < 5; times += 1) await shout('198.51.100.4');
  expect(await door(world, '198.51.100.4')).toBe(SHUT);
  expect(await door(world, '198.51.100.5')).toBe(OPEN);
  expect(world.logs).toEqual(['198.51.100.4 sends what no page does: shut out for 2 s']);
  world.clock.now += 60_000;
  expect(await door(world, '198.51.100.4')).toBe(OPEN);

  // Whoever has one address of an IPv6 network has them all.
  for (let host = 1; host <= 5; host += 1) await shout(`2001:db8:1:2::${host}`);
  expect(await door(world, '2001:db8:1:2:aaaa::1')).toBe(SHUT);
  expect(await door(world, '2001:db8:1:3::1')).toBe(OPEN);
});

test('an address has a bounded number of sockets that said nothing', async () => {
  await using world = await makeWorld();
  const address = '198.51.100.4';
  const silent = await Promise.all(Array.from({ length: 32 }, () => from(world, address)));
  expect(await door(world, address)).toBe(SHUT);
  expect(await door(world, '198.51.100.5')).toBe(OPEN);
  await silent[0]?.ask('hello', { protocol: 1, token: await world.token(1), password: PASSWORD });
  expect(await door(world, address)).toBe(OPEN); // one that is somebody's does not count
});

test('a member has a bounded number of pages, and the next one is told', async () => {
  await using world = await makeWorld();
  const pages: TestPage[] = [];
  for (let count = 0; count < 20; count += 1) pages.push(await world.page(1));
  const late = await world.connect();
  const hello = { protocol: 1, token: await world.token(1) };
  expect(await late.refused('hello', hello)).toMatchObject({
    code: 'too_many',
    fix: 'Close some of them.',
  });
  expect(await closing(late)).toBe(4400);
  await world.page(2);
  pages[0]?.socket.close();
  await pages[1]?.ask('box.add', box); // by its answer the relay has seen the close
  await (await world.connect()).ask('hello', hello);
});

test('a page that left while its token was looked at is not one of them', async () => {
  await using world = await makeWorld();
  const answer = Promise.withResolvers<void>();
  world.hub.slow = answer.promise;
  const hello = { protocol: 1, token: await world.token(1), password: PASSWORD };
  const left = await Promise.all(Array.from({ length: 20 }, () => world.connect()));
  for (const page of left) page.raw({ id: 1, t: 'hello', ...hello });
  while (world.hub.asked === 0) await Bun.sleep(1);
  for (const page of left) page.socket.close();
  for (const page of left) await closing(page);
  answer.resolve();
  const page = await world.page(1);
  expect((await page.ask('provider.models', {})).length).toBe(0);
});

test('a page has a bounded number of requests at once, and the next one is told', async () => {
  const answer = Promise.withResolvers<void>();
  await using world = await makeWorld({
    async fetch() {
      await answer.promise;
      return Response.json({ data: [{ id: 'm1' }] });
    },
  });
  const page = await world.page();
  const asked = Array.from({ length: 64 }, () =>
    page.ask('provider.set', { name: 'p', url: 'https://p.example.com/v1', key: 'k' }),
  );
  expect((await page.refused('provider.models', {})).code).toBe('too_many');
  answer.resolve();
  await Promise.all(asked);
  expect((await page.ask('provider.models', {})).length).toBe(1);
});

test('a member has a bounded number of terminals over all pages', async () => {
  await using world = await makeWorld();
  const [page, other] = [await world.page(1), await world.page(1)];
  const { id } = await page.ask('box.add', box);
  const host = world.ssh.at(id);
  const input = { session: host.tell(1, 'idle', { kind: 'shell' }).id, cols: 80, rows: 24 };
  const open = async (from: TestPage) => (await from.refused('term.open', input)).code;
  const count = (codes: readonly string[]) => codes.filter((code) => code === 'ok').length;

  const terminal = host.terminal.bind(host);
  host.terminal = async () => {
    throw new TypeError('no such session');
  };
  await Promise.all(Array.from({ length: 40 }, () => open(page)));
  host.terminal = terminal;

  const codes = await Promise.all(Array.from({ length: 50 }, (_, n) => open(n % 2 ? page : other)));
  expect(count(codes)).toBe(32); // asked for all at once
  expect(new Set(codes)).toEqual(new Set(['ok', 'too_many']));
  other.socket.close();
  while (!host.terms.some(({ closed }) => closed)) await Bun.sleep(1);
  expect(await open(page)).toBe('ok');
  const stranger = await world.page(2);
  const theirs = await stranger.ask('box.add', box);
  const session = world.ssh.at(theirs.id).tell(1, 'idle', { kind: 'shell' }).id;
  await stranger.ask('term.open', { ...input, session });
});

test('every server knows whose it is: what they read is bounded for all of one member', async () => {
  await using world = await makeWorld();
  for (const user of [1, 2]) {
    const { id } = await (await world.page(user)).ask('box.add', box);
    expect(world.ssh.at(id).env.member).toBe(`gh:${user}`);
  }
});

test('an answer for a page that is gone is not written out', async () => {
  await using world = await makeWorld();
  const page = await world.page();
  const { id } = await page.ask('box.add', box);
  const { promise, resolve } = Promise.withResolvers<void>();
  let written = 0;
  const large = Object.assign([], { toJSON: () => (written += 1) });
  world.ssh.at(id).dirs = async () => {
    await promise;
    return large;
  };
  page.raw({ id: 50, t: 'box.dirs', box: id });
  await page.ask('box.watch', { boxes: [id] });
  page.socket.close();
  while (!world.ssh.at(id).calls.includes('watch false')) await Bun.sleep(1);
  resolve();
  await Bun.sleep(5);
  expect(written).toBe(0);
});

test('what a member sends at once is bounded over all pages, and the small still goes', async () => {
  await using world = await makeWorld();
  const [page, other, stranger] = [await world.page(1), await world.page(1), await world.page(2)];
  const paste = (from: TestPage, kilobytes: number) => from.type(9, 'x'.repeat(kilobytes * 1024));
  paste(page, 1000);
  paste(other, 1000);
  await page.ask('box.watch', { boxes: [] });
  await other.ask('box.watch', { boxes: [] });
  paste(page, 200);
  expect(await closing(page)).toBe(4400);
  await other.ask('box.watch', { boxes: [] });
  paste(stranger, 1000);
  await stranger.ask('box.watch', { boxes: [] });
  world.clock.now += 1_000;
  paste(other, 200);
  await other.ask('box.watch', { boxes: [] });
});

test('a fault at a key press ends one socket, not the relay', async () => {
  await using world = await makeWorld();
  const [page, other] = [await world.page(1), await world.page(2)];
  const { id } = await page.ask('box.add', box);
  const host = world.ssh.at(id);
  const session = host.tell(1, 'idle', { kind: 'shell' }).id;
  const terminal = host.terminal.bind(host);
  host.terminal = async (...args) => ({
    ...(await terminal(...args)),
    write() {
      throw new TypeError('the channel is broken');
    },
  });
  const { term } = await page.ask('term.open', { session, cols: 80, rows: 24 });
  page.type(term, 'ls\r');
  expect(await closing(page)).toBe(1011);
  expect(world.logs.join('\n')).toContain('the channel is broken');
  await other.ask('provider.models', {});
  await world.page(1);
});
