import { expect, test } from 'bun:test';
import type { Box, Session } from '@web/protocol';
import { hubNotifier, noticeOf } from './notify';

const notice = { title: 't', body: 'b', session: 's' };

const make = (answers: readonly (() => Response)[]) => {
  const asked: { readonly url: string; readonly init: RequestInit }[] = [];
  const slept: number[] = [];
  const logs: string[] = [];
  const notifier = hubNotifier({
    hub: 'https://lol.example.com',
    fetch: async (url, init) => {
      asked.push({ url, init });
      return (answers[asked.length - 1] ?? answers.at(-1) ?? (() => new Response()))();
    },
    sleep: async (millis) => {
      slept.push(millis);
    },
    log: (line) => logs.push(line),
  });
  return { notifier, asked, slept, logs };
};

const status =
  (code: number, headers = {}) =>
  () =>
    new Response(null, { status: code, headers });

test('gives up after three tries, and says so', async () => {
  const { notifier, asked, slept, logs } = make([
    () => {
      throw new TypeError('offline');
    },
    status(503),
  ]);
  expect(await notifier.send('gh:1', 't1', notice)).toBe('dropped');
  expect(asked).toHaveLength(3);
  expect(slept).toEqual([5_000, 10_000]);
  expect(logs).toHaveLength(1);
});

test('a token that is refused is not tried again, and neither is a message that is', async () => {
  const refused = make([status(401)]);
  expect(await refused.notifier.send('gh:1', 't1', notice)).toBe('refused');
  const wrong = make([status(422)]);
  expect(await wrong.notifier.send('gh:1', 't1', notice)).toBe('dropped');
  expect([refused.asked.length, wrong.asked.length]).toEqual([1, 1]);
});

test('sends as the member, and waits as long as the hub asks for', async () => {
  const { notifier, asked, slept } = make([status(429, { 'retry-after': '7' }), status(200)]);
  expect(await notifier.send('gh:1', 't1', notice)).toBe('sent');
  expect(slept).toEqual([7_000]);
  expect(asked[0]?.url).toBe('https://lol.example.com/api/notify');
  expect(new Headers(asked[0]?.init.headers).get('authorization')).toBe('Bearer t1');
  expect(JSON.parse(String(asked[0]?.init.body))).toEqual(notice);
});

test('a hub that hangs does not pile messages up, and one member takes no place of another', async () => {
  const { promise, resolve } = Promise.withResolvers<Response>();
  const notifier = hubNotifier({
    hub: 'https://lol.example.com',
    fetch: async (_url, init) =>
      new Headers(init.headers).get('authorization') === 'Bearer t1' ? promise : new Response(),
  });
  const send = () => notifier.send('gh:1', 't1', notice);
  const waiting = Array.from({ length: 150 }, send);
  expect(await send()).toBe('dropped');
  expect(await notifier.send('gh:2', 't2', notice)).toBe('sent');
  resolve(new Response());
  const ends = await Promise.all(waiting);
  expect(ends.filter((end) => end === 'sent')).toHaveLength(20);
  expect(await send()).toBe('sent');
});

test('the message holds neither the words of the agent nor the address of the server', () => {
  const session = {
    id: 'b.1',
    name: 'acme/shop',
    state: 'asking',
    goal: 'secret goal',
    reason: 'secret reason',
    prs: [],
    startedAt: 0,
    changedAt: 1_000,
  } as unknown as Session;
  const box = { name: '203.0.113.7', host: '203.0.113.7' } as unknown as Box;
  expect(noticeOf(session, box)).toEqual({
    title: 'acme/shop: a question for you',
    body: '1 min',
    session: 'b.1',
  });
  const prs = [1, 2].map((number) => ({ number, state: 'open' }));
  const done = { ...session, state: 'done' as const, prs, changedAt: 7_500_000 };
  expect(noticeOf(done, { ...box, name: 'shop' })).toMatchObject({
    title: 'acme/shop: done',
    body: 'shop · 2 pull requests · 2 h 5 min',
  });
});

test('a lol in a terminal goes by no folder: the path of one may name a server', () => {
  const box = { name: 'shop', host: '203.0.113.7' } as unknown as Box;
  for (const name of ['acme/shop', 'mnt/db.example.com/data', '~']) {
    const session = { id: 'b.1', kind: 'shell', state: 'done', prs: [], name, dir: `/w/${name}` };
    const { title, body } = noticeOf(session as never, box);
    expect(title).toBe('lol: done');
    expect(body).toContain('shop');
    expect(body).not.toContain(name);
  }
});
