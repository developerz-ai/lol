import { afterEach, describe, expect, mock, test } from 'bun:test';
import type { LinkEvent } from '@web/protocol';
import { ADA, aHub, deckOver, HOME, signedOut, why } from '../../../test/deck';
import { aBox, aSession, settle } from '../../../test/relay';
import type { Hub } from './hub';
import type { Deck, HubRelay } from './types';

// The browser's Solid: under `bun test` its name answers the server's, where nothing reacts.
mock.module('solid-js', () => require('../../../../../node_modules/solid-js/dist/solid.js'));
const { flush } = await import('solid-js');
const { createDeck, hostOf } = await import('./deck');

const { open, stopAll } = deckOver(createDeck, flush);
afterEach(stopAll);

const PLACE = { host: '203.0.113.7', port: 22, user: 'dev' };

describe('looking and not looking', () => {
  const start = async () => {
    const world = open();
    await settle();
    await world.welcome({ boxes: [aBox('b1'), aBox('b2')], sessions: [aSession('s1', 'b1')] });
    await settle();
    return world;
  };

  test('boxes somebody looks at are named to the relay, once for all that open together', async () => {
    const { deck, host } = await start();
    const asked = () => host.socket.asked.filter((each) => each.t === 'box.watch');
    const before = asked().length;
    const stop = [deck.watch('home/b1'), deck.watch('home/b2'), deck.watch('home/b1')];
    deck.watch('gone/b1')();
    await settle();
    expect(asked()).toHaveLength(before + 1);
    expect(asked().at(-1)?.boxes).toEqual(['b1', 'b2']);
    stop[0]?.();
    stop[1]?.();
    await settle();
    expect(asked().at(-1)?.boxes).toEqual(['b1']);
    host.show(false);
    expect(asked().at(-1)?.boxes).toEqual([]);
    host.show(true);
    expect(asked().at(-1)?.boxes).toEqual(['b1']);
  });

  test('what is in front of somebody is named to the relay, and nothing while they are elsewhere', async () => {
    const { deck, host } = await start();
    const looked = () => host.socket.last('session.look')?.sessions;
    expect(looked()).toEqual([]);
    const stop = [deck.look('home/s1'), deck.look('home/s1')];
    await settle();
    expect(looked()).toEqual(['s1']);
    // Another window has the focus, and this one may still be seen beside it.
    host.worked = false;
    host.show(true);
    expect(looked()).toEqual([]);
    expect(host.socket.last('box.watch')?.boxes).toEqual([]);
    host.worked = true;
    host.show(true);
    expect(looked()).toEqual(['s1']);
    // At once, and not when the page lets go of its terminals half a minute later.
    host.show(false);
    expect(looked()).toEqual([]);
    host.show(true);
    for (const each of stop) each();
    await settle();
    expect(looked()).toEqual([]);
  });

  test('going from one terminal to the next has the relay look at no server anew', async () => {
    const { deck, host } = await start();
    const count = (name: 'box.watch' | 'session.look'): number =>
      host.socket.asked.filter(({ t }) => t === name).length;
    const stop = deck.look('home/s1');
    await settle();
    const [watched, looked] = [count('box.watch'), count('session.look')];
    stop();
    deck.look('home/s2');
    await settle();
    expect([count('box.watch') - watched, count('session.look') - looked]).toEqual([0, 1]);
    deck.watch('home/b1');
    await settle();
    expect([count('box.watch') - watched, count('session.look') - looked]).toEqual([1, 1]);
  });

  test('hidden for a while it lets go of what it follows, and comes back to the same byte', async () => {
    const { deck, host } = await start();
    const heard: string[] = [];
    const seen: (readonly LinkEvent[])[] = [];
    const stop = deck.follow('home/s1', {
      start: (from) => void heard.push(`start ${from}`),
      events: (batch) => {
        heard.push(`${batch.from}-${batch.to}`);
        seen.push(batch.events);
      },
    });
    await host.socket.answer('session.open', { from: 10, todo: [] });
    host.socket.push({ t: 'events', session: 's1', from: 10, to: 20, events: [] });
    const screen: string[] = [];
    const term = deck.terminal(
      'home/s1',
      { cols: 80, rows: 24 },
      { open: () => screen.push('open'), data: () => screen.push('data'), end: () => undefined },
    );
    await host.socket.answer('term.open', { term: 4 });
    host.socket.term(4, new Uint8Array([1]));
    term.write('x');
    term.size(90, 24);
    expect(host.socket.bytes).toHaveLength(1);
    expect(host.socket.last('term.size')).toMatchObject({ term: 4, cols: 90 });

    host.show(false);
    await host.pass(10_000);
    host.show(true);
    host.show(false);
    expect(host.socket.last('session.leave')).toBeUndefined();
    await host.pass(30_000);
    expect(host.socket.last('session.leave')).toMatchObject({ session: 's1' });
    expect(host.socket.last('term.close')).toMatchObject({ term: 4 });
    host.show(true);
    await settle();
    expect(host.socket.last('session.open')).toMatchObject({ session: 's1', from: 20 });
    await host.socket.answer('session.open', { from: 20, todo: [] });
    await host.socket.answer('term.open', { term: 5 });
    host.socket.push({ t: 'term.end', term: 5 });
    expect(heard).toEqual(['start 10', '10-20']);
    expect(screen).toEqual(['open', 'data', 'open']);
    stop();
    expect(
      await why(
        Promise.resolve(deck.follow('gone/s', { start: () => undefined, events: () => undefined })),
      ),
    ).toBe('it worked');
  });

  test('a hub that does not answer says so, and is asked again by hand', async () => {
    const world = aHub([]);
    let isAway = true;
    const start: Hub['start'] = () =>
      isAway ? Promise.reject(new RangeError('no answer')) : world.hub.start();
    const { deck } = open({ ...world, hub: { ...world.hub, start } });
    await settle();
    flush();
    expect([deck.ready(), deck.hubWhy()?.code]).toEqual([true, 'no_hub']);
    await deck.askHub();
    expect(deck.hubWhy()?.code).toBe('no_hub');
    isAway = false;
    await deck.askHub();
    flush();
    expect([deck.ready(), deck.hubWhy()]).toEqual([true, undefined]);
  });

  test('asked by hand while it is asked by itself, the hub answers both at once', async () => {
    const world = aHub([]);
    const starts: { resolve(): void; reject(why: Error): void }[] = [];
    const start: Hub['start'] = () => {
      const held = Promise.withResolvers<void>();
      starts.push(held);
      return held.promise.then(() => world.hub.start());
    };
    const { deck } = open({ ...world, hub: { ...world.hub, start } });
    const byHand = deck.askHub();
    expect(starts).toHaveLength(1);
    starts[0]?.reject(new RangeError('no answer'));
    await byHand;
    expect(deck.hubWhy()?.code).toBe('no_hub');
    const again = [deck.askHub(), deck.askHub()];
    starts[1]?.resolve();
    await Promise.all(again);
    flush();
    expect([starts.length, deck.hubWhy()]).toEqual([2, undefined]);
  });

  test('a session on a relay that is not there fails in words', () => {
    const { deck } = open(aHub([]));
    const said: string[] = [];
    deck.follow('gone/s', {
      start: () => undefined,
      events: () => undefined,
      failed: (problem) => said.push(problem.code),
    });
    expect(said).toEqual(['offline']);
  });

  test('the clock ticks while somebody looks, and is right at once when they come back', async () => {
    const { deck, host } = await start();
    const began = host.time;
    await host.pass(3000);
    flush();
    expect(deck.now()).toBe(began + 3000);
    host.show(false);
    await host.pass(60_000);
    flush();
    expect(deck.now()).toBe(began + 3000);
    host.show(true);
    flush();
    expect(deck.now()).toBe(began + 63_000);
    await host.pass(1000);
    flush();
    expect(deck.now()).toBe(began + 64_000);
    deck.stop();
    await host.pass(5000);
    flush();
    expect(deck.now()).toBe(began + 64_000);
  });

  test('a stopped deck leaves nothing behind', async () => {
    const { deck, host } = await start();
    deck.stop();
    expect(host.listeners).toBe(0);
    expect(host.socket.closed).toBe(true);
    expect(host.read('lol.deck')).toContain('b1');
  });
});

describe('relays come and go', () => {
  test('a wrong password joins nothing and leaves no row', async () => {
    const { deck, host, world } = open(aHub([]));
    await settle();
    const joined = why(deck.join({ address: 'https://new.example.com', password: 'no' }));
    await settle();
    host.socket.onopen?.();
    await settle();
    await host.socket.refuse('hello', 'bad_password');
    expect(await joined).toBe('bad_password');
    flush();
    expect(deck.relays()).toEqual([]);
    expect(world.removed).toEqual(['new']);
  });

  test('joined, renamed, left', async () => {
    const { deck, host, world, welcome } = open(aHub([]));
    await settle();
    const joining = deck.join({ address: 'https://new.example.com', password: 'yes', name: 'n' });
    await settle();
    await welcome({ boxes: [aBox('b1')] });
    const relay = await joining;
    flush();
    expect(relay.name).toBe('n');
    expect(deck.boxIds()).toEqual(['new/b1']);
    await deck.rename('new', 'other');
    flush();
    expect(world.renamed).toEqual([['new', 'other']]);
    expect(deck.relays()[0]?.name).toBe('other');
    const left = deck.leave('new');
    await settle();
    const kept = [{ ...PLACE, name: 'box-1', keys: ['ssh-ed25519 AAAA lol'] }];
    await host.socket.answer('leave', kept);
    await left;
    flush();
    expect(deck.keysLeft()).toEqual(kept);
    deck.keysSeen();
    flush();
    expect(deck.keysLeft()).toEqual([]);
    expect(deck.relays()).toEqual([]);
    expect(deck.boxIds()).toEqual([]);
    expect(world.removed).toEqual(['new']);
  });

  describe('while the hub has yet to say which there are', () => {
    /** It answers when it is told to, with what it had when it was asked. */
    const slowly = (relays: readonly HubRelay[]) => {
      const world = aHub();
      const listed = [...relays];
      const answers: (() => void)[] = [];
      /** What takes one off its list waits for this. */
      const removal = { waits: Promise.resolve() };
      const hub: Hub = {
        ...world.hub,
        start: () => {
          const { promise, resolve } = Promise.withResolvers<Awaited<ReturnType<Hub['start']>>>();
          const start = { me: ADA, relays: [...listed] };
          answers.push(() => resolve(start));
          return promise;
        },
        add: async (input) => {
          const given = await world.hub.add(input);
          listed.push(given.relay);
          return given;
        },
        rename: async (id, name) => {
          listed.splice(
            0,
            listed.length,
            ...listed.map((one) => (one.id === id ? { ...one, name } : one)),
          );
        },
        remove: async (id) => {
          await removal.waits;
          listed.splice(0, listed.length, ...listed.filter((relay) => relay.id !== id));
        },
      };
      const answer = async (): Promise<void> => {
        for (const each of answers.splice(0)) each();
        await settle();
        flush();
      };
      return { world: { ...world, hub }, answer, removal };
    };
    const joinIn = (deck: Deck) => {
      const seen = { joined: false };
      void deck.join({ address: 'https://new.example.com', password: 'yes' }).then(() => {
        seen.joined = true;
      });
      return seen;
    };
    const names = (deck: Deck) => deck.relays().map((relay) => relay.id);

    test('one is joined, and an answer from before that does not end it', async () => {
      const { world, answer } = slowly([]);
      const { deck, host, welcome } = open(world);
      const seen = joinIn(deck);
      await settle();
      await answer();
      expect(names(deck)).toEqual(['new']);
      await welcome();
      expect(seen.joined).toBe(true);
      await answer();
      expect([names(deck), deck.ready()]).toEqual([['new'], true]);
      expect(host.sockets).toHaveLength(1);
    });

    test('nor does it take away one that is in already', async () => {
      const { world, answer } = slowly([]);
      const { deck, welcome } = open(world);
      const seen = joinIn(deck);
      await settle();
      await welcome({ boxes: [aBox('b1')] });
      expect(seen.joined).toBe(true);
      await answer();
      await answer();
      expect([names(deck), deck.boxIds()]).toEqual([['new'], ['new/b1']]);
    });

    /** Of somebody who was here before: the relay is there before the hub has said a word. */
    const again = async () => {
      const before = open();
      await settle();
      before.deck.stop();
      const { world, ...rest } = slowly([HOME]);
      const { deck } = open(world, before.host);
      expect(names(deck)).toEqual(['home']);
      return { deck, ...rest };
    };

    test('one that was left does not come back', async () => {
      const { deck, answer } = await again();
      await deck.leave('home');
      await answer();
      await answer();
      expect([names(deck), deck.ready()]).toEqual([[], true]);
    });

    test('nor one that is still being left: the hub names it until it has heard of that', async () => {
      const { deck, answer, removal } = await again();
      const { promise, resolve } = Promise.withResolvers<void>();
      removal.waits = promise;
      const left = deck.leave('home');
      await answer();
      await answer();
      expect([names(deck), deck.ready()]).toEqual([[], true]);
      resolve();
      await left;
      flush();
      expect(names(deck)).toEqual([]);
    });

    test('one that got another name keeps it', async () => {
      const { deck, answer } = await again();
      await deck.rename('home', 'other');
      await answer();
      expect(deck.relays()[0]?.name).toBe('other');
      await answer();
      expect(deck.relays()[0]?.name).toBe('other');
    });
  });

  test('what relays left on servers is said before the hub answers, also when it fails, and adds up', async () => {
    const world = aHub();
    const { promise, reject } = Promise.withResolvers<void>();
    const remove = () => promise;
    const { deck, host, welcome } = open({ ...world, hub: { ...world.hub, remove } });
    await settle();
    await welcome({});
    const left = why(deck.leave('home'));
    await settle();
    await host.socket.answer('leave', [{ ...PLACE, name: 'box-1', keys: ['k'] }]);
    flush();
    expect(deck.keysLeft()).toEqual([{ ...PLACE, name: 'box-1', keys: ['k'] }]);
    expect(deck.relays()).toEqual([]);
    reject(new RangeError('no network'));
    expect(await left).toBe('no_hub');

    const joined = deck.join({ address: 'https://new.example.com', password: 'yes' });
    await settle();
    await welcome({});
    await joined;
    flush();
    const other = why(deck.leave('new'));
    await settle();
    await host.socket.answer('leave', [{ ...PLACE, name: 'box-2', keys: ['l'] }]);
    await other;
    flush();
    expect(deck.keysLeft().map(({ name }) => name)).toEqual(['box-1', 'box-2']);
  });

  test('one that the hub could not take off its list is there again when it lists it', async () => {
    const first = open();
    await settle();
    first.deck.stop();
    const world = aHub();
    let away = true;
    const orAway = async <T>(answer: Promise<T>): Promise<T> => {
      if (away) throw new RangeError('no network');
      return await answer;
    };
    const { deck, host } = open(
      {
        ...world,
        hub: {
          ...world.hub,
          start: () => orAway(world.hub.start()),
          remove: (id) => orAway(world.hub.remove(id)),
        },
      },
      first.host,
    );
    await settle();
    expect(await why(deck.leave('home'))).toBe('no_hub');
    flush();
    expect(deck.relays()).toEqual([]);
    away = false;
    await host.pass(15_000);
    flush();
    expect(deck.relays()).toHaveLength(1);
  });

  test('joining one that is there keeps it, whatever comes of it; one that is gone can be left', async () => {
    const { deck, host, world } = open();
    await settle();
    const again = why(deck.join({ address: HOME.address, password: 'no' }));
    await settle();
    host.socket.onopen?.();
    await settle();
    await host.socket.refuse('hello', 'not_member');
    expect(await again).toBe('not_member');
    flush();
    expect(deck.relays()).toHaveLength(1);
    expect(world.removed).toEqual([]);
    deck.relays()[0]?.retry();
    expect(host.sockets).toHaveLength(3);
    await deck.leave('home');
    expect(world.removed).toEqual(['home']);
  });

  test('signed out while asking for a token', async () => {
    const world = aHub();
    const { signedOut: out } = open({
      ...world,
      hub: {
        ...world.hub,
        access: async () => {
          throw signedOut;
        },
      },
    });
    await settle();
    expect(out()).toBe(1);
  });

  test('a file goes to its relay with a token', async () => {
    const { deck, host } = open();
    await settle();
    host.onPost = () => ({ id: 'u', at: 3, path: 'tmp/a.png' });
    expect(await deck.upload('home/s1', new File(['abc'], 'a.png'))).toBe('tmp/a.png');
    expect(host.posted[0]?.url.href).toStartWith('https://home.example.com/upload?session=s1');
    expect(host.posted[0]?.token).toBe('t');
  });

  test('a file goes to a path of a server, and over another one only with the stamp of that', async () => {
    const { deck, host } = open();
    await settle();
    const file = new File(['abc'], 'a.png');
    host.onPost = () => ({ id: 'u', at: 3, path: '/w/a b.png' });
    const sent = { box: 'b1', path: '/w/a b.png', size: '3', at: '0' };
    expect(await deck.put('home/b1', '/w/a b.png', file)).toBe('/w/a b.png');
    await deck.put('home/b1', '/w/a b.png', file, { seen: '1-2-3' });
    expect(host.posted.map(({ url }) => Object.fromEntries(url.searchParams))).toEqual([
      sent,
      { ...sent, over: '1', seen: '1-2-3' },
    ]);
  });
});

test('an address in a sentence is its host', () => {
  expect(hostOf('https://relay.example.com:8443')).toBe('relay.example.com:8443');
  expect(hostOf('relay')).toBe('relay');
});
