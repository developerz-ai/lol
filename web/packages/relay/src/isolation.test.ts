// One member can neither see nor touch what is another's: for every request there is. The table is
// typed over all of them, so a new request does not compile until it says how it is kept apart.
import { expect, test } from 'bun:test';
import { allowHost } from '@ultimat3/testing';
import type { Call } from '@web/protocol';
import { makeWorld } from './testing/world';

interface Theirs {
  readonly box: string;
  readonly session: string;
  readonly term: number;
}

type Attack =
  /** Names something of the other member's: refused as if it did not exist. */
  | ((theirs: Theirs) => object)
  /** Names nothing: answered from the own rows. What the answer must not hold is checked below. */
  | { readonly own: object };

const TABLE: { readonly [C in Exclude<Call, 'hello'>]: Attack } = {
  renew: { own: { token: 'none' } },
  leave: { own: {} },
  'box.add': { own: { host: '203.0.113.7', port: 22, user: 'root' } },
  'box.edit': ({ box }) => ({ box, name: 'mine' }),
  'box.remove': ({ box }) => ({ box }),
  'box.setup': ({ box }) => ({ box }),
  'box.reconnect': ({ box }) => ({ box, password: 'x', accept: 'SHA256:abc' }),
  'box.watch': { own: { boxes: [] } },
  'box.history': ({ box }) => ({ box }),
  'box.dirs': ({ box }) => ({ box }),
  'box.clone': ({ box }) => ({ box, repo: 'acme/shop' }),
  'files.list': ({ box }) => ({ box, dir: '/w' }),
  'files.changed': ({ box }) => ({ box, dir: '/w' }),
  'files.find': ({ box }) => ({ box, dirs: ['/w'], paths: ['a'] }),
  'files.names': ({ box }) => ({ box, dir: '/w' }),
  'files.read': ({ box }) => ({ box, path: '/w/a' }),
  'files.bytes': ({ box }) => ({ box, path: '/w/a', at: 0, length: 1 }),
  'files.write': ({ box }) => ({ box, path: '/w/a', text: 'x', stamp: '0'.repeat(64) }),
  'box.reclaim': ({ box }) => ({ box }),
  'box.clean': ({ box }) => ({ box, ids: ['x'] }),
  'box.github': ({ box }) => ({ box }),
  'session.start': ({ box }) => ({ box, dir: '/w', kind: 'shell' }),
  'session.open': ({ session }) => ({ session }),
  'session.leave': ({ session }) => ({ session }),
  'session.earlier': ({ session }) => ({ session, before: 5 }),
  'session.say': ({ session }) => ({ session, text: 'rm -rf /' }),
  'session.esc': ({ session }) => ({ session }),
  'session.answer': ({ session }) => ({ session, picks: [0] }),
  'session.reset': ({ session }) => ({ session }),
  'session.resume': ({ session }) => ({ session }),
  'session.seen': ({ session }) => ({ session }),
  'session.look': { own: { sessions: [] } },
  'session.close': ({ session }) => ({ session }),
  'term.open': ({ session }) => ({ session, cols: 80, rows: 24 }),
  'term.size': ({ term }) => ({ term, cols: 1, rows: 1 }),
  'term.seen': ({ term }) => ({ term, bytes: 1 }),
  'term.close': ({ term }) => ({ term }),
  'provider.set': { own: { name: 'router', url: 'https://b.example.com', key: 'key-of-mallory' } },
  'provider.remove': () => ({ name: 'router' }),
  'provider.connect': { own: { url: 'https://nothing.example.com' } },
  'provider.models': { own: {} },
  'defaults.set': { own: { model: 'router/other' } },
  'key.set': { own: { privateKey: 'mallory' } },
  'key.make': { own: {} },
  'key.forget': { own: {} },
};

const calls = Object.entries(TABLE) as [keyof typeof TABLE, Attack][];

test.each(calls)('%s reaches nothing of another member', async (call, attack) => {
  await using world = await makeWorld();
  const ann = await world.page(1, { notify: 'notify-of-ann' });
  const added = await ann.ask('box.add', { host: '203.0.113.7', port: 22, user: 'root' });
  const host = world.ssh.at(added.id);
  const session = host.tell(1, 'working', { goal: 'goal of ann' }).id;
  await ann.ask('session.open', { session });
  const { term } = await ann.ask('term.open', { session, cols: 80, rows: 24 });
  const set = { name: 'router', url: 'https://a.example.com', key: 'key-of-ann-1234' };
  await ann.ask('provider.set', set);
  await ann.ask('defaults.set', { model: 'router/m1' });
  const theirs = world.store.of('gh:1');
  theirs.replaceKey(
    { ...theirs.key(), publicKey: 'the next one' },
    Number.MAX_SAFE_INTEGER,
    new Set(),
  );
  const rows = () =>
    JSON.stringify([
      theirs.boxes(),
      theirs.key(),
      theirs.oldKey(added.id),
      theirs.providers(),
      theirs.model(),
      theirs.notifyToken(),
      theirs.state(session),
    ]);
  const [before, asked] = [rows(), host.calls.length];

  const mallory = await world.connect();
  const token = await world.token(2);
  const snapshot = await mallory.ask('hello', {
    protocol: 1,
    token,
    password: 'open sesame',
  });
  expect(snapshot).toMatchObject({ boxes: [], sessions: [], providers: [] });
  expect(snapshot.defaults.model).toBeNull();
  ann.pushes.length = 0;

  if (typeof attack === 'function') {
    const problem = await mallory.refused(call, attack({ box: added.id, session, term }));
    expect(problem.code).toBe('not_found');
  } else {
    const answer = await mallory.refused(call, attack.own);
    expect(JSON.stringify(answer)).not.toContain('ann');
    expect(JSON.stringify(answer)).not.toContain(added.id);
  }
  expect(rows()).toBe(before);
  expect(host.calls.length).toBe(asked);
  expect(host.follows[0]?.closed).toBe(false);
  expect(host.terms[0]).toMatchObject({ closed: false, typed: [] });
  expect(ann.closed).toBeNull();
  expect(ann.pushes).toEqual([]);

  // And what happens on Ann's box is told to Ann alone.
  host.tell(1, 'asking');
  host.events.box(host.box());
  await ann.until(() => ann.pushes.length === 2);
  expect(JSON.stringify(mallory.pushes)).not.toContain(added.id);
});

test('box.watch of a box of somebody else watches nothing', async () => {
  await using world = await makeWorld();
  const ann = await world.page(1);
  const { id } = await ann.ask('box.add', { host: '203.0.113.7', port: 22, user: 'root' });
  const mallory = await world.page(2);
  await mallory.ask('box.watch', { boxes: [id] });
  expect(world.ssh.at(id).calls).toEqual(['open null']);
});

test('bytes for a terminal of somebody else go nowhere', async () => {
  await using world = await makeWorld();
  const ann = await world.page(1);
  const { id } = await ann.ask('box.add', { host: '203.0.113.7', port: 22, user: 'root' });
  const host = world.ssh.at(id);
  const session = host.tell(1, 'idle').id;
  const { term } = await ann.ask('term.open', { session, cols: 80, rows: 24 });
  const mallory = await world.page(2);
  mallory.type(term, 'rm -rf /\r');
  await mallory.ask('provider.models', {});
  expect(host.terms[0]?.typed).toEqual([]);
});

test('a file for a session of somebody else is refused, and so is a part of their upload', async () => {
  await using world = await makeWorld();
  allowHost(world.url);
  const ann = await world.page(1);
  await world.page(2);
  const { id } = await ann.ask('box.add', { host: '203.0.113.7', port: 22, user: 'root' });
  const session = world.ssh.at(id).tell(1, 'idle').id;
  const send = async (user: number, query: string) => {
    const response = await fetch(`http://${world.url}/upload?session=${session}&name=a&${query}`, {
      method: 'POST',
      headers: {
        origin: 'https://lol.example.com',
        authorization: `Bearer ${await world.token(user)}`,
      },
      body: 'ab',
    });
    return { status: response.status, body: await response.json() };
  };
  expect((await send(2, 'size=4&at=0')).body.error.code).toBe('not_found');
  const first = await send(1, 'size=4&at=0');
  expect(first.body).toMatchObject({ at: 2, path: null });
  expect((await send(2, `size=4&at=2&id=${first.body.id}`)).body.error.code).toBe('not_found');
  expect((await send(1, `size=4&at=2&id=${first.body.id}`)).body.path).toBe('up/a');
  expect((await send(3, 'size=4&at=0')).status).toBe(403);
  expect(world.ssh.at(id).calls.at(-1)).toBe(`upload "${session}" "a" 4 4`);
});
