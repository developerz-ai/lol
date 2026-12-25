// A store over a hub and relays in memory. The store itself is handed in: its test loads it over
// the browser's Solid, and what this file imported would be there before.
import type { Snapshot } from '@web/protocol';
import type { createDeck as CreateDeck } from '../app/deck/store/deck';
import { problemOf } from '../app/deck/store/error';
import type { Hub } from '../app/deck/store/hub';
import { aSnapshot, FakeHost, settle } from './relay';

export const HOME = { id: 'home', name: 'home', address: 'https://home.example.com' };
export const WORK = { id: 'work', name: 'work', address: 'https://work.example.com' };
export const ADA = { uid: 'gh:1', login: 'ada', name: 'Ada', avatar: null };

/** What the hub's client rejects with when nobody is signed in. */
export const signedOut = Object.assign(new RangeError('no'), { code: 'X_UNAUTHENTICATED' });

export interface World {
  readonly hub: Hub;
  readonly removed: string[];
  readonly renamed: [string, string][];
}

export const aHub = (relays = [HOME]): World => {
  const removed: string[] = [];
  const renamed: [string, string][] = [];
  const access = { token: 't', expiresAt: Number.MAX_SAFE_INTEGER, notify: 'n' };
  return {
    removed,
    renamed,
    hub: {
      start: async () => ({ me: ADA, relays }),
      access: async () => access,
      add: async ({ address, name }) => ({
        relay: [HOME, WORK].find((each) => each.address === address) ?? {
          id: 'new',
          name: name ?? 'new',
          address,
        },
        access,
      }),
      rename: async (id, name) => void renamed.push([id, name]),
      remove: async (id) => void removed.push(id),
    },
  };
};

export const deckOver = (createDeck: typeof CreateDeck, flush: () => void) => {
  const stops: (() => void)[] = [];
  const open = (world = aHub(), host = new FakeHost()) => {
    let out = 0;
    const deck = createDeck({
      hub: world.hub,
      host,
      words: (code, { address }) => ({ code, message: `${code} ${address}` }),
      signedOut: () => {
        out += 1;
      },
    });
    stops.push(() => deck.stop());
    flush();
    const welcome = async (
      snapshot: Partial<Snapshot> = {},
      socket = host.socket,
    ): Promise<void> => {
      socket.onopen?.();
      await settle();
      await socket.answer('hello', aSnapshot(snapshot));
      flush();
    };
    return { deck, host, world, welcome, signedOut: () => out };
  };
  /** After each test: every deck it opened, and what else it began. */
  const stopAll = (): void => {
    for (const stop of stops.splice(0)) stop();
  };
  return { open, stops, stopAll };
};

export const why = async (promise: Promise<unknown>): Promise<string> =>
  promise.then(
    () => 'it worked',
    (error: unknown) => problemOf(error).code,
  );
