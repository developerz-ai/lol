// The deck's one store: all relays behind one interface (`types.ts`).

import type { Box, KeptKeys, Me, Problem, Sample, Session, Vitals } from '@web/protocol';
import { createMemo, createRoot } from 'solid-js';
import { needsYou } from '../parts/state';
import type { Host } from './browser';
import { byName } from './by-name';
import { forgetKept, type Kept, onForgotten, readKept, writeKept } from './cache';
import type { OwnCode } from './connection';
import { problemOf, relayError } from './error';
import type { Hub } from './hub';
import { answerIn, inputOut, relayPart, wireId } from './ids';
import { quiet, Relay } from './relay';
import { type HubCode, spokenHub } from './spoken-hub';
import { createCell, createTable, sameList } from './table';
import type { Deck, DeckId, HubRelay, Sending } from './types';
import { type UploadCode, upload } from './upload';

export type DeckWords = (
  code: OwnCode | UploadCode | HubCode,
  vars: { readonly address: string },
) => Problem;

export interface DeckInput {
  readonly hub: Hub;
  readonly host: Host;
  readonly words: DeckWords;
  /** Nobody is signed in any more, or somebody else is: the page goes where one can. */
  readonly signedOut: () => void;
}

/** What is kept for the next visit is written at most this often. */
const KEEP_MS = 10_000;
/** The hub is asked again after this when it could not be reached. */
const HUB_AGAIN_MS = 15_000;
const TICK_MS = 1000;
/** Hidden this long, the page counts as closed: a phone then gets the relay's messages. */
const REST_MS = 30_000;

const NONE: readonly DeckId[] = [];

export const createDeck = (input: DeckInput): Deck & { stop(): void } =>
  createRoot((dispose) => {
    const { host, words } = input;
    const tables = {
      boxes: createTable<Box>((box) => box.name),
      vitals: createTable<Vitals>(() => ''),
      history: createTable<readonly Sample[]>(() => ''),
      sessions: createTable<Session>((one) => `${one.box} ${one.beside} ${one.startedAt}`),
    };
    const me = createCell<Me | undefined>(undefined);
    const ready = createCell(false);
    const hubWhy = createCell<Problem | undefined>(undefined);
    const relays = createCell<readonly Relay[]>([]);
    const keysLeft = createCell<readonly KeptKeys[]>([]);
    const now = createCell(host.now());
    let all: readonly Relay[] = [];
    let who: Me | undefined;
    let stopped = false;
    const watching = new Map<DeckId, number>();
    const looking = new Map<DeckId, number>();
    const partOf = (all: ReadonlyMap<DeckId, number>, relay: string): readonly string[] =>
      [...all.keys()].filter((id) => relayPart(id) === relay).map(wireId);

    let resting: (() => void) | undefined;

    // Kept for the next visit.
    let keeping: (() => void) | undefined;
    let keeps = true;
    const keepNow = (): void => {
      keeping?.();
      keeping = undefined;
      // A tab that was left open does not write its list over that of who signed in after.
      if (keeps && who !== undefined && host.whoIsHere() === who.uid) {
        writeKept(host, { me: who, relays: all.map((relay) => relay.keep()) });
      }
    };
    const keep = (): void => {
      if (!stopped) keeping ??= host.later(keepNow, KEEP_MS);
    };

    /** The next one at this computer may be somebody else. */
    const forget = (): void => {
      keeps = false;
      forgetKept(host);
    };
    const distrust = (): void => {
      if (!keeps) return;
      // Whose it is and which relays they were stays; what they said goes.
      if (who !== undefined && host.whoIsHere() === who.uid) {
        const relays = all.map((relay) => ({ ...relay.keep(), boxes: [], sessions: [] }));
        writeKept(host, { me: who, relays });
      }
      keeps = false;
    };
    /**
     * What is kept stays: whoever comes back after months finds the draft again. Should it be
     * somebody else, `readKept` takes it away before anything is drawn.
     */
    const goAway = (): void => {
      if (stopped) return;
      keeps = false;
      stop();
      input.signedOut();
    };

    const hub = spokenHub(input.hub, {
      words: (code) => words(code, { address: '' }),
      online: host.online,
      signedOut: goAway,
    });
    const setAll = (next: readonly Relay[]): void => {
      all = next;
      relays.write(next);
    };
    const make = (relay: HubRelay, kept?: Kept): Relay =>
      new Relay({
        relay,
        kept: kept?.relays.find((each) => each.id === relay.id),
        host,
        tables,
        access: () => hub.access(relay.id),
        words: (code, address) => words(code, { address: hostOf(address) }),
        changed: keep,
        watched: () => (host.visible() ? partOf(watching, relay.id) : []),
        looked: () => (host.looked() ? partOf(looking, relay.id) : []),
      });
    const linkOf = (id: DeckId): Relay | undefined => {
      const relay = relayPart(id);
      return all.find((each) => each.id === relay);
    };
    const sure = (id: DeckId): Relay => {
      const relay = linkOf(id);
      if (relay === undefined) throw relayError(words('offline', { address: '' }));
      return relay;
    };

    // The last visit's state first, then what is true. Drawn only for who is known to be here:
    // else it waits until the hub has said whether it is theirs.
    const kept = readKept(host);
    if (kept !== undefined && host.whoIsHere() !== undefined) {
      who = kept.me;
      me.write(kept.me);
      setAll(kept.relays.map((relay) => make(relay, kept)));
    }
    /** Left here. The hub names them until it has heard of it. */
    const left = new Set<string>();
    /** Calls off the next try of a hub that did not answer; `undefined` while none waits. */
    let hubLater: (() => void) | undefined;
    const begin = async (): Promise<void> => {
      hubLater?.();
      hubLater = undefined;
      const asked = all;
      try {
        const start = await hub.start();
        if (stopped) return;
        // Somebody joined, renamed or left a relay meanwhile: this answer is from before that.
        if (all !== asked) return await begin();
        const listed = start.relays.filter(({ id }) => !left.has(id));
        const mine = kept?.me.uid === start.me.uid ? kept : undefined;
        const owner = who ?? kept?.me;
        if (owner !== undefined && owner.uid !== start.me.uid) {
          for (const relay of all) relay.stop();
          setAll([]);
          forgetKept(host);
        }
        who = start.me;
        me.write(start.me);
        for (const relay of all) {
          if (!listed.some((each) => each.id === relay.id)) relay.stop();
        }
        setAll(
          listed.map((each) => {
            const known = all.find(
              (relay) => relay.id === each.id && relay.address === each.address,
            );
            if (known === undefined) {
              const made = make({ id: each.id, name: each.name, address: each.address }, mine);
              made.connection.start(each.access === undefined ? {} : { access: each.access });
              return made;
            }
            known.rename(each.name);
            return known;
          }),
        );
        hubWhy.write(undefined);
        ready.write(true);
        // At once: a draft that is typed now has an owner.
        keepNow();
      } catch (error) {
        if (stopped || problemOf(error).code === 'signed_out') return;
        // Without the hub there is no new token, but a relay may still be there.
        hubWhy.write(problemOf(error));
        ready.write(true);
        hubLater = host.later(() => void begin(), HUB_AGAIN_MS);
      }
    };
    for (const relay of all) relay.connection.start();
    void begin();

    let untick: (() => void) | undefined;
    /** What says how long ago something was; a page nobody sees needs none. */
    const tick = (): void => {
      untick?.();
      if (!host.visible()) return;
      now.write(host.now());
      untick = host.later(tick, TICK_MS);
    };
    untick = host.later(tick, TICK_MS);
    const undo = [
      host.onWake(() => {
        if (hubLater !== undefined) void begin();
        for (const relay of all) relay.connection.wake();
      }),
      host.onVisible(() => {
        tick();
        resting?.();
        resting = undefined;
        if (host.visible()) {
          const here = host.whoIsHere();
          if (who !== undefined && here !== undefined && here !== who.uid) {
            goAway();
            return;
          }
          for (const relay of all) relay.rest(false);
        } else {
          keepNow();
          resting = host.later(() => {
            for (const relay of all) relay.rest(true);
          }, REST_MS);
        }
        for (const relay of all) {
          relay.sendWatched();
          relay.sendLooked();
        }
      }),
      () => untick?.(),
      onForgotten(host, goAway),
    ];
    const stop = (): void => {
      if (stopped) return;
      keepNow();
      stopped = true;
      hubLater?.();
      for (const each of undo) each();
      for (const relay of all) relay.connection.stop();
      dispose();
    };

    const boxIds = createMemo<readonly DeckId[]>(
      () => {
        tables.boxes.watch();
        return tables.boxes
          .values()
          .toSorted(byName)
          .map((box) => box.id);
      },
      { equals: sameList },
    );
    /** Sessions by what they lie under: a box, or `beside` a session. */
    const groups = createMemo(() => {
      tables.sessions.watch();
      const sorted = tables.sessions
        .values()
        .toSorted(
          (a, b) =>
            Number(a.kind === 'shell') - Number(b.kind === 'shell') ||
            a.startedAt - b.startedAt ||
            (a.id < b.id ? -1 : 1),
        );
      const under = new Map<DeckId, DeckId[]>();
      const add = (key: DeckId, id: DeckId): void => {
        const list = under.get(key);
        if (list === undefined) under.set(key, [id]);
        else list.push(id);
      };
      for (const one of sorted) if (one.beside !== null) add(one.beside, one.id);
      for (const one of sorted) if (one.beside === null) add(one.box, one.id);
      return under;
    });
    const sessionIds = (box?: DeckId): readonly DeckId[] =>
      box === undefined
        ? boxIds().flatMap((id) => groups().get(id) ?? NONE)
        : (groups().get(box) ?? NONE);
    const needs = createMemo<readonly DeckId[]>(
      () => {
        tables.sessions.watch();
        return tables.sessions
          .values()
          .map((one) => tables.sessions.get(one.id) ?? one)
          .filter(needsYou)
          .toSorted((a, b) => a.changedAt - b.changedAt || (a.id < b.id ? -1 : 1))
          .map((one) => one.id);
      },
      { equals: sameList },
    );

    const call: Deck['call'] = async (at, name, ask) => {
      const relay = sure(at);
      const wire = inputOut(ask) as typeof ask;
      const out = await relay.connection.call(name, wire);
      // The pushes say the same; whoever waited for the answer sees it at once.
      if (name === 'box.add' || name === 'box.edit') relay.putBox(out as Box);
      if (name === 'session.start' || name === 'session.resume') relay.putSession(out as Session);
      if (name === 'key.set' || name === 'key.make') relay.setKey(out as never);
      if (name === 'defaults.set') relay.setDefaults(out as never);
      return answerIn(relay.id, name, out) as typeof out;
    };

    const send = (
      at: DeckId,
      to: Readonly<Record<string, string>>,
      file: File,
      options: Sending | undefined,
    ): Promise<string> => {
      const relay = sure(at);
      return upload({
        address: relay.address,
        to,
        file,
        token: () => relay.connection.token(),
        host,
        words: (code) => words(code, { address: hostOf(relay.address) }),
        onProgress: options?.onProgress,
        signal: options?.signal,
      });
    };

    const drop = async (id: string): Promise<void> => {
      linkOf(id)?.stop();
      left.add(id);
      setAll(all.filter((relay) => relay.id !== id));
      keepNow();
      try {
        await hub.remove(id);
      } catch (error) {
        left.delete(id);
        throw error;
      }
    };

    /**
     * Counts the places that show each, and tells its relay when that changes. Several change at
     * once when a page opens: one request says all of them.
     */
    const counter = (all: Map<DeckId, number>, send: (relay: Relay) => void) => {
      const telling = new Set<Relay>();
      const tell = (id: DeckId): void => {
        const relay = linkOf(id);
        if (relay === undefined || telling.has(relay)) return;
        telling.add(relay);
        queueMicrotask(() => {
          telling.delete(relay);
          if (!stopped) send(relay);
        });
      };
      /** One more place, until the returned function is called. */
      return (id: DeckId): (() => void) => {
        all.set(id, (all.get(id) ?? 0) + 1);
        tell(id);
        return () => {
          const left = (all.get(id) ?? 1) - 1;
          if (left > 0) all.set(id, left);
          else all.delete(id);
          tell(id);
        };
      };
    };
    const watch = counter(watching, (relay) => relay.sendWatched());
    const look = counter(looking, (relay) => relay.sendLooked());

    return {
      me: me.read,
      ready: ready.read,
      hubWhy: hubWhy.read,
      askHub: begin,
      relays: relays.read,
      relayOf: (id) => {
        const relay = relayPart(id);
        return relays.read().find((each) => each.id === relay);
      },
      join: async ({ address, password, name }) => {
        const given = await hub.add({ address, name });
        let relay = linkOf(given.relay.id);
        const fresh = relay === undefined;
        if (relay === undefined) {
          relay = make(given.relay);
          setAll([...all, relay]);
        }
        const why = await relay.joined({ password, access: given.access });
        if (why === undefined) return relay;
        // A wrong address or password leaves no row behind that never works.
        if (fresh) await drop(relay.id).catch(quiet);
        throw relayError(why);
      },
      rename: async (id, name) => {
        await hub.rename(id, name);
        linkOf(id)?.rename(name);
        // A list, though nothing on it moved: `begin` sees that its answer may have the old name.
        setAll([...all]);
        keep();
      },
      leave: async (id) => {
        const { connection } = sure(id);
        // One that is gone for good can still be taken off the list.
        const servers = connection.online ? await connection.call('leave', {}) : null;
        // Before the hub is asked, which may take its time or fail.
        if (servers?.length) keysLeft.write([...keysLeft.read(), ...servers]);
        await drop(id);
      },
      keysLeft: keysLeft.read,
      keysSeen: () => keysLeft.write([]),
      boxIds,
      box: (id) => tables.boxes.get(id),
      vitals: (id) => tables.vitals.get(id),
      history: (id) => tables.history.get(id) ?? [],
      loadHistory: async (id) => {
        await linkOf(id)?.loadHistory(wireId(id));
      },
      watch,
      look,
      sessionIds,
      session: (id) => tables.sessions.get(id),
      beside: (id) => groups().get(id) ?? NONE,
      needs,
      call,
      follow: (session, sink) => {
        const relay = linkOf(session);
        if (relay !== undefined) return relay.followers.add(session, sink);
        sink.failed?.(words('offline', { address: '' }));
        return quiet;
      },
      terminal: (session, size, sink) => sure(session).terminals.add(session, size, sink),
      upload: (session, file, options) =>
        send(session, { session: wireId(session), name: file.name }, file, options),
      put: async (box, path, file, options) => {
        let isTaken = false;
        const to = { box: wireId(box), path, ...(options?.isOver === true && { over: '1' }) };
        try {
          return await send(box, to, file, {
            ...options,
            onProgress: (sent) => {
              isTaken = true;
              options?.onProgress?.(sent);
            },
          });
        } catch (error) {
          const problem = problemOf(error);
          // A relay of before 1.18 knows of files for a session alone, and looks for that.
          if (isTaken || problem.code !== 'not_found') throw error;
          throw relayError({ ...problem, code: 'invalid' });
        }
      },
      now: now.read,
      forget,
      distrust,
      stop,
    };
  });

/** `relay.example.com` out of its origin, for a sentence. */
export const hostOf = (address: string): string => {
  try {
    return new URL(address).host;
  } catch {
    return address;
  }
};
