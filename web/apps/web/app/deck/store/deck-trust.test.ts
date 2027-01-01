// Relays are other people's programs and devices have more than one owner: what neither may do.
import { afterEach, describe, expect, mock, test } from 'bun:test';
import type { Me } from '@web/protocol';
import { ADA, aHub, deckOver, HOME, WORK, why } from '../../../test/deck';
import { aBox, aSession, aSnapshot, FakeHost, settle } from '../../../test/relay';

// The browser's Solid: under `bun test` its name answers the server's, where nothing reacts.
mock.module('solid-js', () => require('../../../../../node_modules/solid-js/dist/solid.js'));
const { flush } = await import('solid-js');
const { createDeck } = await import('./deck');

const { open, stopAll } = deckOver(createDeck, flush);
afterEach(stopAll);

const BOB: Me = { uid: 'gh:2', login: 'bob', name: 'Bob', avatar: null };
const DRAFT = 'lol.draft.home/s1';

/** The browser of somebody who was here: a server, a session and a draft. */
const visited = async (): Promise<FakeHost> => {
  const { host, deck, welcome } = open();
  await settle();
  await welcome({ boxes: [aBox('b1')], sessions: [aSession('s1', 'b1')] });
  host.write(DRAFT, 'half a thought');
  deck.stop();
  const next = new FakeHost();
  for (const [key, value] of host.kept) next.write(key, value);
  return next;
};
/** A hub where this one is signed in; it answers when it is told to. */
const hubOf = (me: Me, relays = [HOME]) => {
  const world = aHub(relays);
  const { promise, resolve } = Promise.withResolvers<void>();
  const start = async () => {
    await promise;
    return { me, relays };
  };
  return { world: { ...world, hub: { ...world.hub, start } }, answer: resolve };
};

describe('a relay that sends what does not fit', () => {
  test('one bad row costs that row, in the greeting and after it', async () => {
    const { deck, host, welcome } = open();
    await settle();
    const bad = { ...aSession('s2', 'b1'), goal: 5 };
    await welcome({
      boxes: [aBox('b1'), { ...aBox('b2'), care: null } as never],
      sessions: [bad as never, aSession('s1', 'b1')],
    });
    host.socket.push({ t: 'session', session: { ...aSession('s1', 'b1'), prs: 'x' } as never });
    host.socket.push({ t: 'session', session: aSession('s3', 'b1') });
    flush();
    expect(deck.relays()[0]?.state()).toBe('online');
    expect(deck.boxIds()).toEqual(['home/b1']);
    expect(deck.sessionIds()).toEqual(['home/s1', 'home/s3']);
    expect(deck.session('home/s1')?.prs).toEqual([]);
  });

  test('what a server or a task is called shows the signs that hide in it, a path stays what it is', async () => {
    const { deck, welcome } = open();
    await settle();
    const odd = 'web\u202e\u200bbew';
    const dir = { path: `/w/${odd}`, name: odd };
    await welcome({
      boxes: [{ ...aBox('b1'), name: odd, recent: [dir] } as never],
      sessions: [{ ...aSession('s1', 'b1'), name: odd, dir: dir.path }],
    });
    const shown = 'web\ufffd\ufffdbew';
    expect([deck.box('home/b1')?.name, deck.session('home/s1')?.name]).toEqual([shown, shown]);
    expect(deck.box('home/b1')?.recent).toEqual([{ path: dir.path, name: shown }]);
    expect(deck.session('home/s1')?.dir).toBe(dir.path);
  });

  test('a bad row that an older page kept is not drawn, nor does it stop the rest', async () => {
    const host = await visited();
    const kept = host.read('lol.deck') ?? '';
    host.write('lol.deck', kept.replace('"goal":"/goal sell more"', '"goal":5'));
    const { deck } = open(hubOf(ADA).world, host);
    expect(deck.boxIds()).toEqual(['home/b1']);
    expect(deck.sessionIds()).toEqual([]);
  });

  test('what made the page fail is not there the next time; whose it was is', async () => {
    const host = await visited();
    const { deck } = open(hubOf(ADA).world, host);
    deck.distrust();
    host.show(false);
    await host.pass(60_000);
    deck.distrust();
    const again = new FakeHost();
    for (const [key, value] of host.kept) again.write(key, value);
    const next = open(hubOf(ADA).world, again);
    expect(next.deck.boxIds()).toEqual([]);
    expect(next.deck.relays().map(({ id }) => id)).toEqual(['home']);
    expect(again.read(DRAFT)).toBe('half a thought');
  });
});

describe('another relay at a known address', () => {
  const STRANGER = { id: 'stranger', name: 'home', version: '1.0.0' };
  const swapped = async () => {
    const host = await visited();
    const world = open(undefined, host);
    host.socket.onopen?.();
    await settle();
    await host.socket.answer('hello', aSnapshot({ relay: STRANGER, boxes: [aBox('evil')] }));
    flush();
    return { ...world, relay: world.deck.relays()[0] };
  };

  test('is told nothing more, and nothing of it is shown', async () => {
    const { deck, host, relay } = await swapped();
    expect(relay?.state()).toBe('refused');
    expect(relay?.why()).toMatchObject({ code: 'relay_changed', seen: 'stranger' });
    expect(deck.boxIds()).toEqual(['home/b1']);
    expect(await why(deck.call('home', 'provider.set', { name: 'x', url: 'y', key: 'z' }))).toBe(
      'offline',
    );
    host.wake();
    await host.pass(120_000);
    expect(host.sockets).toHaveLength(1);
    expect(host.socket.asked.map(({ t }) => t)).toEqual(['hello']);
  });

  test('the next visit asks again: the first id is the one that counts', async () => {
    const { deck, host } = await swapped();
    deck.stop();
    const next = open(undefined, host);
    host.socket.onopen?.();
    await settle();
    await host.socket.answer('hello', aSnapshot({ relay: STRANGER }));
    expect(next.deck.relays()[0]?.why()?.code).toBe('relay_changed');
  });

  test('also with the password of a join link', async () => {
    const { deck, host } = await swapped();
    const joining = why(deck.join({ address: HOME.address, password: 'secret' }));
    await settle();
    host.socket.onopen?.();
    await settle();
    await host.socket.answer('hello', aSnapshot({ relay: STRANGER }));
    expect(await joining).toBe('relay_changed');
    expect(deck.relays()).toHaveLength(1);
  });

  test('is taken when its owner says so, that one and no third', async () => {
    const { deck, host, relay } = await swapped();
    relay?.accept();
    host.socket.onopen?.();
    await settle();
    await host.socket.answer('hello', aSnapshot({ relay: { ...STRANGER, id: 'third' } }));
    expect(relay?.why()).toMatchObject({ code: 'relay_changed', seen: 'third' });
    relay?.accept();
    host.socket.onopen?.();
    await settle();
    await host.socket.answer(
      'hello',
      aSnapshot({ relay: { ...STRANGER, id: 'third' }, boxes: [aBox('new')] }),
    );
    flush();
    expect(relay?.state()).toBe('online');
    expect(deck.boxIds()).toEqual(['home/new']);
    // It is the one that is known from now on.
    host.socket.drop();
    await host.pass(1000);
    host.socket.onopen?.();
    await settle();
    await host.socket.answer('hello', aSnapshot());
    expect(relay?.why()).toMatchObject({ code: 'relay_changed', seen: 'relay' });
    // There is nothing to say yes to once it is let in, or only gone.
    relay?.retry();
    host.socket.drop();
    flush();
    const { length } = host.sockets;
    relay?.accept();
    expect(host.sockets).toHaveLength(length);
  });
});

describe('two people at one device', () => {
  test('another tab signs out: this one lets go of its relays and writes nothing back', async () => {
    const { deck, host, welcome, signedOut } = open(aHub([HOME, WORK]));
    await settle();
    await welcome({ boxes: [aBox('b1')] });
    expect(host.sockets).toHaveLength(2);
    host.forget();
    host.lose('lol.deck');
    expect(signedOut()).toBe(1);
    expect(host.sockets.every((socket) => socket.closed)).toBe(true);
    host.show(false);
    await host.pass(3_600_000);
    deck.stop();
    expect([...host.kept]).toEqual([]);
    expect(host.sockets).toHaveLength(2);
    expect(signedOut()).toBe(1);
  });

  test('somebody else signs in: nothing of the first is drawn at any moment, nor left', async () => {
    const host = await visited();
    host.here = BOB.uid;
    const { world, answer } = hubOf(BOB, []);
    const { deck } = open(world, host);
    expect([deck.boxIds(), deck.sessionIds(), deck.relays(), deck.me()]).toEqual([
      [],
      [],
      [],
      undefined,
    ]);
    expect([...host.kept]).toEqual([]);
    answer();
    await settle();
    flush();
    expect(deck.me()).toEqual(BOB);
    expect(deck.boxIds()).toEqual([]);
    expect(host.read('lol.deck')).toContain('gh:2');
  });

  test('nobody knows who is here: nothing is drawn or taken until the hub has said it', async () => {
    const first = await visited();
    first.here = undefined;
    const bob = hubOf(BOB, []);
    const theirs = open(bob.world, first);
    expect(theirs.deck.boxIds()).toEqual([]);
    expect(first.read(DRAFT)).toBe('half a thought');
    first.here = BOB.uid;
    bob.answer();
    await settle();
    flush();
    expect(theirs.deck.boxIds()).toEqual([]);
    expect(first.read(DRAFT)).toBeNull();

    const second = await visited();
    second.here = undefined;
    const ada = hubOf(ADA);
    const { deck } = open(ada.world, second);
    second.here = ADA.uid;
    ada.answer();
    await settle();
    flush();
    expect(deck.boxIds()).toEqual(['home/b1']);
    expect(second.read(DRAFT)).toBe('half a thought');
  });

  test('a tab left open does not write its list over that of the next one', async () => {
    const { host, welcome, signedOut } = open();
    await settle();
    await welcome({ boxes: [aBox('b1')] });
    host.show(false);
    host.here = BOB.uid;
    host.write('lol.deck', 'of bob');
    host.socket.push({ t: 'box', box: aBox('b2') });
    await host.pass(20_000);
    expect(host.read('lol.deck')).toBe('of bob');
    expect(signedOut()).toBe(0);
    // Looked at again it is nobody's: it goes, and leaves alone what is not its own.
    host.show(true);
    expect(signedOut()).toBe(1);
    expect(host.sockets.every((socket) => socket.closed)).toBe(true);
    expect(host.read('lol.deck')).toBe('of bob');
  });

  test('a draft has an owner from the first moment on', async () => {
    const { host } = open();
    await settle();
    expect(host.read('lol.deck')).toContain('gh:1');
  });
});
