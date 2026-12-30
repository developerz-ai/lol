// The relays of a fake deck: a signal, and what a real relay does to them when it is asked.
import type { Box, Call, Input, KeptKeys, Output, Provider } from '@web/protocol';
import { createSignal } from 'solid-js';
import type { Deck, RelayLink } from '../store/types';
import { box, type Change, type SceneRelay } from './scene';

/** What a relay says to a call; `at` is whom it was asked of. */
export type Answer<C extends Call> = (
  input: Input<C>,
  at: string,
) => Output<C> | Promise<Output<C>>;
export type Answers = { [C in Call]?: Answer<C> };

export interface FakeRelays {
  readonly deck: Pick<
    Deck,
    'relays' | 'relayOf' | 'join' | 'rename' | 'leave' | 'keysLeft' | 'keysSeen'
  >;
  readonly answers: Answers;
  set(id: string, next: Change<SceneRelay>): void;
}

const hostOf = (address: string): string => address.replace(/^https?:\/\//, '').split('/')[0] ?? '';

const STEPS = ['connect', 'system', 'memory', 'lol', 'providers', 'github', 'workspace'] as const;

export const fakeRelays = (parts: {
  readonly relays: readonly SceneRelay[];
  /** What a relay that is joined later looks like. */
  readonly model: SceneRelay;
  readonly now: () => number;
  /** Why the next `join` is refused, if it is. */
  readonly refusal: () => Error | undefined;
  readonly boxes: () => readonly Box[];
  readonly setBoxes: (change: (all: readonly Box[]) => readonly Box[]) => void;
}): FakeRelays => {
  const [relays, setRelays] = createSignal<readonly SceneRelay[]>(parts.relays);
  const [keysLeft, setKeysLeft] = createSignal<readonly KeptKeys[]>([]);
  const links = new Map<string, RelayLink>();
  const find = (id: string): SceneRelay | undefined => relays().find((relay) => relay.id === id);
  const idOf = (at: string): string => at.split('/')[0] ?? '';
  const set = (id: string, next: Change<SceneRelay>): void => {
    setRelays((all) =>
      all.map((relay) => (relay.id === id ? ({ ...relay, ...next } as SceneRelay) : relay)),
    );
  };

  /** One object for each, as the deck has it: what is in it changes, it does not. */
  const linkOf = (id: string): RelayLink | undefined => {
    if (find(id) === undefined) return undefined;
    const known = links.get(id);
    if (known !== undefined) return known;
    const read = (): SceneRelay => find(id) ?? parts.model;
    const link: RelayLink = {
      id,
      get name() {
        return read().name;
      },
      get address() {
        return read().address;
      },
      state: () => read().state,
      why: () => read().why,
      seenAt: () => {
        const seen = read().seenAt;
        return seen === undefined ? parts.now() : seen;
      },
      info: () => {
        const { name, oldKeyDays } = read();
        return { id, name, version: '0.1.0', ...(oldKeyDays === undefined ? {} : { oldKeyDays }) };
      },
      key: () => read().key,
      providers: () => read().providers,
      defaults: () => read().defaults,
      providerFailed: () => read().providerFailed,
      retry: () => set(id, { state: 'connecting' }),
      accept: () => set(id, { state: 'online', why: undefined }),
    };
    links.set(id, link);
    return link;
  };

  const saveProvider = (id: string, provider: Provider): void => {
    const others = find(id)?.providers ?? [];
    const known = others.some((each) => each.name === provider.name);
    set(id, {
      providers: known
        ? others.map((each) => (each.name === provider.name ? provider : each))
        : [...others, provider],
    });
  };

  return {
    set,
    deck: {
      relays: () => relays().flatMap(({ id }) => linkOf(id) ?? []),
      relayOf: (id) => linkOf(idOf(id)),
      join: async ({ address, name }) => {
        const id = 'new';
        const host = hostOf(address);
        const joined: SceneRelay = {
          ...parts.model,
          id,
          name: name ?? host,
          address: host,
          state: 'connecting',
          providers: [],
          defaults: { model: null },
        };
        // On the list while it is asked, and off it again when it says no.
        const others = relays().filter((relay) => relay.id !== id);
        setRelays([...others, joined]);
        await Promise.resolve();
        const no = parts.refusal();
        if (no !== undefined) {
          setRelays(others);
          throw no;
        }
        set(id, { state: 'online' });
        return linkOf(id) as RelayLink;
      },
      rename: async (id, name) => set(id, { name }),
      leave: async (id) => {
        const { keeps = [] } = find(id) ?? {};
        setRelays((all) => all.filter((relay) => relay.id !== id));
        parts.setBoxes((all) => all.filter((each) => idOf(each.id) !== id));
        setKeysLeft((all) => [...all, ...keeps]);
      },
      keysLeft,
      keysSeen: () => void setKeysLeft([]),
    },
    answers: {
      'box.add': ({ host, port, user, name }, at) => {
        const relay = idOf(at);
        const order = parts.boxes().length;
        const made = box(relay, `box-${order + 1}`, parts.now(), order, {
          name: name ?? host,
          host,
          port,
          user,
          state: 'connecting',
          setup: STEPS.map((id) => ({ id, state: 'todo' })),
        });
        // Not known before it answered.
        const { facts: _, vitals: __, ...fresh } = made;
        parts.setBoxes((all) => [...all, fresh]);
        return fresh;
      },
      'box.remove': ({ box: id }) => {
        parts.setBoxes((all) => all.filter((each) => each.id !== id));
        return null;
      },
      'box.edit': ({ box: id, name, limit }) => {
        const old = parts.boxes().find((each) => each.id === id) as Box;
        const edited = { ...old, name: name ?? old.name, limit: limit ?? old.limit };
        parts.setBoxes((all) => all.map((each) => (each.id === id ? edited : each)));
        return edited;
      },
      'provider.set': ({ name, url, key, sort }, at) => {
        const old = find(idOf(at))?.providers.find((each) => each.name === name);
        const saved: Provider = {
          name,
          url,
          key: key?.slice(-4) ?? old?.key ?? null,
          sort: sort ?? null,
          models: 12,
          addedAt: old?.addedAt ?? parts.now(),
        };
        saveProvider(idOf(at), saved);
        return saved;
      },
      'provider.remove': ({ name }, at) => {
        const providers = find(idOf(at))?.providers ?? [];
        set(idOf(at), { providers: providers.filter((each) => each.name !== name) });
        return null;
      },
      'provider.connect': ({ url }) => ({
        url: `${url.startsWith('http') ? url : `https://${url}`}/approve`,
        code: 'LOLX-4242',
        expiresAt: parts.now() + 600_000,
      }),
      'defaults.set': (defaults, at) => {
        set(idOf(at), { defaults });
        return defaults;
      },
      'key.set': (_, at) => {
        const key = { ...parts.model.key, source: 'brought' as const };
        set(idOf(at), { key });
        return key;
      },
      'key.make': (_, at) => {
        const key = { ...parts.model.key, publicKey: 'ssh-ed25519 AAAAnew lol-relay' };
        set(idOf(at), { key });
        return key;
      },
      'key.forget': (_, at) => {
        parts.setBoxes((all) =>
          all.map(({ oldKeyUntil, ...box }) =>
            oldKeyUntil === undefined || idOf(box.id) === idOf(at) ? box : { ...box, oldKeyUntil },
          ),
        );
        return null;
      },
    },
  };
};
