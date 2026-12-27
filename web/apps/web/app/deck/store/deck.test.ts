import { afterEach, describe, expect, mock, test } from 'bun:test';
import type { Problem, Vitals } from '@web/protocol';
import { ADA, aHub, deckOver, HOME, signedOut, WORK, why } from '../../../test/deck';
import { aBox, aSession, FakeHost, settle } from '../../../test/relay';

// The browser's Solid: under `bun test` its name answers the server's, where nothing reacts.
mock.module('solid-js', () => require('../../../../../node_modules/solid-js/dist/solid.js'));
const { createEffect, createRoot, flush } = await import('solid-js');
const { createDeck } = await import('./deck');

const { open, stops, stopAll } = deckOver(createDeck, flush);
afterEach(stopAll);

const vitals = (at: number, cpu: number): Vitals => ({
  at,
  cpu,
  load: [1, 1, 1],
  mem: { used: 50, total: 100 },
  swap: { used: 0, total: 0 },
  disk: { used: 10, total: 100 },
  net: { rx: 1, tx: 2 },
  top: [],
});

describe('the first moment', () => {
  test('no session any more: the page is sent away, and the draft waits for its owner', async () => {
    const first = open();
    await settle();
    await first.welcome({ boxes: [aBox('b1')] });
    first.host.show(false);
    const world = aHub();
    const host = Object.assign(new FakeHost(), { kept: new Map(first.host.kept) });
    expect(host.read('lol.deck')).toContain('b1');
    host.write('lol.draft.home/s1', 'half a thought');
    const before = [...host.kept];
    const { deck, signedOut: out } = open(
      {
        ...world,
        hub: {
          ...world.hub,
          start: async () => {
            throw signedOut;
          },
        },
      },
      host,
    );
    await settle();
    expect(out()).toBe(1);
    expect(deck.ready()).toBe(false);
    expect(host.listeners).toBe(0);
    await host.pass(60_000);
    expect([...host.kept]).toEqual(before);
    expect(host.sockets.every((socket) => socket.closed)).toBe(true);
  });

  test('signing out leaves nothing for the next one at this computer', async () => {
    const { deck, host, welcome } = open();
    await settle();
    await welcome({ boxes: [aBox('b1')] });
    host.show(false);
    expect(host.read('lol.deck')).toContain('b1');
    host.write('lol.draft.home/s1', 'half a thought');
    deck.forget();
    await host.pass(20_000);
    deck.stop();
    expect([...host.kept]).toEqual([]);
  });

  test('a first visit has the token with the list, and keeps none of it', async () => {
    const world = aHub();
    let asked = 0;
    const access = { token: 'with the list', expiresAt: Number.MAX_SAFE_INTEGER, notify: 'n' };
    const { host, welcome } = open({
      ...world,
      hub: {
        ...world.hub,
        start: async () => ({ me: ADA, relays: [{ ...HOME, access }] }),
        access: async (relay) => {
          asked += 1;
          return world.hub.access(relay);
        },
      },
    });
    await settle();
    await welcome({ boxes: [aBox('b1')] });
    expect(host.socket.last('hello')).toMatchObject({ token: 'with the list' });
    expect(asked).toBe(0);
    host.show(false);
    expect(host.read('lol.deck')).toContain('b1');
    expect([...host.kept.values()].join()).not.toContain('with the list');
  });

  test('back at a hub that was away: asked when somebody looks, not at the end of a pause', async () => {
    const world = aHub();
    let asked = 0;
    const { host } = open({
      ...world,
      hub: {
        ...world.hub,
        start: async () => {
          asked += 1;
          throw new RangeError('no network');
        },
      },
    });
    await settle();
    expect(asked).toBe(1);
    host.wake();
    await settle();
    expect(asked).toBe(2);
    // One at a time, and the pause begins anew.
    await host.pass(14_000);
    expect(asked).toBe(2);
    await host.pass(1000);
    expect(asked).toBe(3);
  });

  test('a hub that is away is asked again; what was kept is there meanwhile', async () => {
    const first = open();
    await settle();
    await first.welcome({ boxes: [aBox('b1')], sessions: [aSession('s1', 'b1')] });
    first.host.show(false);
    let away = true;
    const world = aHub();
    const { deck, host, welcome } = open(
      {
        ...world,
        hub: {
          ...world.hub,
          start: async () => {
            if (away) throw new RangeError('no network');
            return world.hub.start();
          },
        },
      },
      Object.assign(new FakeHost(), { kept: first.host.kept }),
    );
    expect(deck.me()?.login).toBe('ada');
    expect(deck.boxIds()).toEqual(['home/b1']);
    expect(deck.session('home/s1')?.box).toBe('home/b1');
    expect(deck.relays()[0]?.state()).toBe('connecting');
    expect(deck.relays()[0]?.seenAt()).toBe(first.host.time);
    expect(host.sockets).toHaveLength(1);
    await settle();
    flush();
    expect(deck.ready()).toBe(true);
    away = false;
    await welcome({ boxes: [aBox('b1')] });
    await host.pass(15_000);
    flush();
    expect(deck.relays()).toHaveLength(1);
    expect(host.sockets[0]?.closed).toBe(false);
  });

  test('somebody else signed in: nothing of the one before is shown', async () => {
    const first = open();
    await settle();
    await first.welcome({ boxes: [aBox('b1')] });
    first.host.show(false);
    const world = aHub([]);
    const { deck, host } = open(
      {
        ...world,
        hub: { ...world.hub, start: async () => ({ me: { ...ADA, uid: 'gh:2' }, relays: [] }) },
      },
      Object.assign(new FakeHost(), { kept: first.host.kept }),
    );
    await settle();
    flush();
    expect(deck.me()?.uid).toBe('gh:2');
    expect(deck.boxIds()).toEqual([]);
    expect(deck.relays()).toEqual([]);
    expect(host.read('lol.deck') ?? '').not.toContain('b1');
  });

  test('a relay the hub does not list any more goes, one with another name keeps its boxes', async () => {
    const first = open(aHub([HOME, WORK]));
    await settle();
    for (const [at, socket] of first.host.sockets.entries()) {
      await first.welcome({ boxes: [aBox(`b${at}`)] }, socket);
    }
    first.host.show(false);
    const { deck } = open(
      aHub([{ ...HOME, name: 'house' }]),
      Object.assign(new FakeHost(), { kept: first.host.kept }),
    );
    expect(deck.boxIds()).toEqual(['home/b0', 'work/b1']);
    await settle();
    flush();
    expect(deck.boxIds()).toEqual(['home/b0']);
    expect(deck.relays()[0]?.name).toBe('house');
  });
});

describe('what the relays say', () => {
  const two = async () => {
    const world = open(aHub([HOME, WORK]));
    await settle();
    const [home, work] = world.host.sockets;
    if (home === undefined || work === undefined) throw new RangeError('two sockets');
    await world.welcome(
      {
        boxes: [aBox('b1', { name: 'web-10' }), aBox('b2', { name: 'Web-2' })],
        sessions: [
          aSession('s2', 'b1', { startedAt: 5 }),
          aSession('s1', 'b1', { startedAt: 2 }),
          aSession('sh', 'b1', { startedAt: 3, kind: 'shell', beside: 's1' }),
        ],
      },
      home,
    );
    await world.welcome({ boxes: [aBox('b1')], sessions: [aSession('s1', 'b1')] }, work);
    return { ...world, home, work };
  };

  test('a relay that was started again does not know its sessions yet: they stay', async () => {
    const { deck, host, welcome } = open();
    await settle();
    const all = [aSession('s1', 'b1'), aSession('s2', 'b1'), aSession('s3', 'b2')];
    await welcome({ boxes: [aBox('b1'), aBox('b2')], sessions: all });
    const lists: (readonly string[])[] = [];
    stops.push(
      createRoot((dispose) => {
        createEffect(
          () => deck.sessionIds(),
          (ids) => void lists.push(ids),
        );
        return dispose;
      }),
    );
    host.socket.drop();
    await host.pass(1000);
    // `b2` is known: what is not said of it is over.
    await welcome({ boxes: [aBox('b1', { state: 'connecting' }), aBox('b2')] });
    expect(deck.sessionIds()).toEqual(['home/s1', 'home/s2']);
    // Numbers of a server that is not read yet say nothing of what runs on it.
    host.socket.push({ t: 'vitals', box: 'b1', vitals: vitals(1000, 5) });
    flush();
    expect(deck.sessionIds()).toEqual(['home/s1', 'home/s2']);
    // One that is said again while its server comes up.
    host.socket.push({ t: 'session', session: aSession('s2', 'b1', { percent: 50 }) });
    host.socket.push({ t: 'box', box: aBox('b1') });
    flush();
    expect(deck.sessionIds()).toEqual(['home/s1', 'home/s2']);
    // Its first numbers after that: the other one ended meanwhile.
    host.socket.push({ t: 'vitals', box: 'b1', vitals: vitals(2000, 5) });
    flush();
    expect(deck.sessionIds()).toEqual(['home/s2']);
    expect(lists.at(-1)).toEqual(['home/s2']);
    expect(lists).not.toContainEqual([]);
  });

  test('what is open is asked for again once such a relay has spoken of it, and not before', async () => {
    const { deck, host, welcome } = open();
    await settle();
    await welcome({ boxes: [aBox('b1')], sessions: [aSession('s1', 'b1')] });
    const ends: unknown[] = [];
    const silent = { open: () => undefined, data: () => undefined };
    deck.terminal('home/s1', { cols: 80, rows: 24 }, { ...silent, end: (why) => ends.push(why) });
    const watch = { start: () => undefined, events: () => undefined };
    deck.follow('home/s1', { ...watch, failed: (why) => ends.push(why) });
    await settle();
    host.socket.drop();
    await host.pass(1000);
    await welcome({ boxes: [aBox('b1', { state: 'connecting' })] });
    await settle();
    const { socket } = host;
    expect([socket.last('term.open'), socket.last('session.open')]).toEqual([undefined, undefined]);
    socket.push({ t: 'session', session: aSession('s1', 'b1') });
    await settle();
    expect(socket.last('term.open')).toMatchObject({ session: 's1', cols: 80 });
    expect(socket.last('session.open')).toMatchObject({ session: 's1' });
    // Told again it is not asked for again.
    socket.push({ t: 'session', session: aSession('s1', 'b1', { percent: 50 }) });
    await settle();
    expect(socket.asked.filter(({ t }) => t === 'term.open')).toHaveLength(1);
    expect(ends).toEqual([]);
  });

  test('a session opened while its server was away is asked for when that is back', async () => {
    const { deck, host, welcome } = open();
    await settle();
    await welcome({
      boxes: [aBox('b1', { state: 'offline' })],
      sessions: [aSession('s1', 'b1'), aSession('s2', 'b1')],
    });
    const { socket } = host;
    const watch = { start: () => undefined, events: () => undefined };
    deck.follow('home/s1', watch);
    await settle();
    await socket.refuse('session.open', 'offline');
    deck.follow('home/s2', watch);
    await settle();
    await socket.answer('session.open', { from: 0, todo: [] });
    socket.push({ t: 'box', box: aBox('b1') });
    socket.push({ t: 'box', box: aBox('b1', { name: 'other' }) });
    await settle();
    const asked = socket.asked.filter(({ t }) => t === 'session.open');
    expect(asked.map(({ session }) => session)).toEqual(['s1', 's2', 's1']);
  });

  test('is one list: servers by name over all relays, sessions in the order they came', async () => {
    const { deck, home } = await two();
    // As a person counts, and whatever the case: `b1`, `Web-2`, `web-10`.
    expect(deck.boxIds()).toEqual(['work/b1', 'home/b2', 'home/b1']);
    home.push({ t: 'box', box: aBox('b1', { name: 'api', order: 7 }) });
    await settle();
    expect(deck.boxIds()).toEqual(['home/b1', 'work/b1', 'home/b2']);
    expect(deck.sessionIds('home/b1')).toEqual(['home/s1', 'home/s2']);
    expect(deck.sessionIds('home/none')).toEqual([]);
    expect(deck.sessionIds()).toEqual(['home/s1', 'home/s2', 'work/s1']);
    expect(deck.beside('home/s1')).toEqual(['home/sh']);
    expect(deck.beside('home/s2')).toEqual([]);
    expect(deck.relayOf('work/s1')?.id).toBe('work');
    expect(deck.relayOf('gone/s1')).toBeUndefined();
    expect(deck.relays()[0]?.info()?.version).toBe('1.0.0');
  });

  test('vitals every two seconds touch no list, and no other box', async () => {
    const { deck, home } = await two();
    const lists: number[] = [];
    const other: unknown[] = [];
    stops.push(
      createRoot((dispose) => {
        createEffect(
          () => [deck.boxIds(), deck.sessionIds(), deck.needs()],
          () => void lists.push(1),
        );
        createEffect(
          () => [deck.box('home/b2'), deck.vitals('home/b2')],
          () => void other.push(1),
        );
        return dispose;
      }),
    );
    flush();
    for (let at = 1; at <= 5; at += 1) {
      home.push({ t: 'vitals', box: 'b1', vitals: vitals(at * 2000, at) });
      flush();
    }
    expect(lists).toHaveLength(1);
    expect(other).toHaveLength(1);
    expect(deck.vitals('home/b1')?.cpu).toBe(5);
    expect(deck.history('home/b1')).toHaveLength(5);
    expect(deck.history('home/b2')).toEqual([]);
  });

  test('what waits for a person is on the list, the longest first, until it does not', async () => {
    const { deck, home, work } = await two();
    expect(deck.needs()).toEqual([]);
    work.push({ t: 'session', session: aSession('s1', 'b1', { state: 'asking', changedAt: 9 }) });
    home.push({
      t: 'session',
      session: aSession('s2', 'b1', { startedAt: 5, state: 'done', unseen: true, changedAt: 4 }),
    });
    flush();
    expect(deck.needs()).toEqual(['home/s2', 'work/s1']);
    home.push({ t: 'session.gone', session: 's2' });
    flush();
    expect(deck.needs()).toEqual(['work/s1']);
  });

  test('a box that went takes its numbers along; one that stayed away while we were gone too', async () => {
    const { deck, home, host, welcome } = await two();
    home.push({ t: 'vitals', box: 'b2', vitals: vitals(1, 1) });
    home.push({ t: 'box.gone', box: 'b2' });
    home.push({ t: 'box.gone', box: 'b2' });
    home.push({ t: 'box', box: aBox('b3', { vitals: vitals(2, 7) }) });
    flush();
    expect(deck.box('home/b2')).toBeUndefined();
    expect(deck.vitals('home/b2')).toBeUndefined();
    expect(deck.vitals('home/b3')?.cpu).toBe(7);
    home.drop();
    flush();
    expect(deck.relays()[0]?.state()).toBe('lost');
    expect(deck.relays()[0]?.why()?.message).toBe('unreachable home.example.com');
    expect(deck.boxIds()).toContain('home/b3');
    await host.pass(500);
    await welcome({ boxes: [aBox('b1')] });
    expect(deck.boxIds()).toEqual(['home/b1', 'work/b1']);
    expect(deck.sessionIds('home/b1')).toEqual([]);
  });

  test('providers, the key and defaults follow pushes and answers', async () => {
    const { deck, home } = await two();
    const relay = deck.relays()[0];
    const provider = {
      name: 'openrouter',
      url: 'https://openrouter.ai/api/v1',
      key: 'abcd',
      sort: null,
      models: 3,
      addedAt: 1,
    } as const;
    const failed: Problem = { code: 'expired', message: 'Too late.' };
    home.push({ t: 'provider.failed', url: 'https://router.example.com', why: failed });
    flush();
    expect(relay?.providerFailed()?.why).toEqual(failed);
    home.push({ t: 'provider', provider });
    home.push({ t: 'provider', provider: { ...provider, models: 4 } });
    flush();
    expect(relay?.providers().map((each) => each.models)).toEqual([4]);
    expect(relay?.providerFailed()).toBeUndefined();
    home.push({ t: 'provider.gone', name: 'openrouter' });
    flush();
    expect(relay?.providers()).toEqual([]);
    const made = deck.call('home', 'key.make', {});
    await settle();
    await home.answer('key.make', { publicKey: 'new', fingerprint: 'f', source: 'made' });
    await made;
    const set = deck.call('home', 'defaults.set', { model: 'a/b' });
    await settle();
    await home.answer('defaults.set', { model: 'a/b' });
    await set;
    flush();
    expect(relay?.key()?.publicKey).toBe('new');
    expect(relay?.defaults()?.model).toBe('a/b');
  });

  test('requests carry the ids of the relay, answers those of the deck', async () => {
    const { deck, home, work } = await two();
    expect(await why(deck.call('gone/x', 'leave', {}))).toBe('offline');
    const started = deck.call('home/b1', 'session.start', {
      box: 'home/b1',
      dir: '/srv',
      kind: 'shell',
      beside: 'home/s1',
    });
    await settle();
    expect(home.last('session.start')).toMatchObject({ box: 'b1', beside: 's1' });
    await home.answer('session.start', aSession('s9', 'b1', { startedAt: 9 }));
    expect((await started).id).toBe('home/s9');
    flush();
    expect(deck.session('home/s9')?.name).toBe('acme/shop');
    const edited = deck.call('work/b1', 'box.edit', { box: 'work/b1', name: 'big' });
    await settle();
    await work.answer('box.edit', aBox('b1', { name: 'big' }));
    expect((await edited).id).toBe('work/b1');
    flush();
    expect(deck.box('work/b1')?.name).toBe('big');
  });

  test('the history of a box begins before the page did', async () => {
    const { deck, home } = await two();
    const minute = 60_000;
    home.push({ t: 'vitals', box: 'b1', vitals: vitals(30 * minute, 9) });
    const asked = deck.loadHistory('home/b1');
    await settle();
    const sample = (at: number) => ({ at, cpu: 1, mem: 1, rx: 0, tx: 0 });
    await home.answer('box.history', [sample(minute), sample(15 * minute), sample(29 * minute)]);
    await asked;
    flush();
    expect(deck.history('home/b1').map((each) => each.at / minute)).toEqual([15, 29, 30]);
    await deck.loadHistory('gone/b1');
  });
});
