// The deck's interface over plain data, for tests and pictures: what is asked is written down, and
// a call answers what a relay would, or what the test says it does.
import type { Box, Call, LinkEvent, Problem, Sample, Session } from '@web/protocol';
import { createSignal } from 'solid-js';
import { byName } from '../store/by-name';
import { relayError } from '../store/error';
import type { Deck, DeckId, FollowSink, TermSink } from '../store/types';
import { type Answer, type Answers, fakeRelays } from './relays';
import { changedIn, pullIn } from './repo';
import { type Change, type Scene, type SceneRelay, session } from './scene';

/** What the deck asks beside the calls of the protocol. */
type Hubs = 'join' | 'rename' | 'leave' | 'hub';

export interface Asked {
  readonly at: string;
  readonly name: Call | Hubs | 'distrust' | 'put';
  readonly input: unknown;
}

export interface Stage {
  readonly deck: Deck;
  /** Every call, oldest first. */
  readonly asked: readonly Asked[];
  /** What was typed into terminals. */
  readonly typed: readonly string[];
  /** The sizes terminals were given. */
  readonly sizes: readonly {
    readonly session: DeckId;
    readonly cols: number;
    readonly rows: number;
  }[];
  /** The servers somebody looks at. */
  watched(): readonly DeckId[];
  /** Answers a call from now on; one that throws refuses it. */
  answer<C extends Call>(name: C, run: Answer<C>): void;
  /** What a relay does by itself, for an answer that does it only now and then. */
  usual<C extends Call>(name: C): Answer<C>;
  /** Takes the files that are brought to a server from now on, or refuses them. */
  onPut(run: (path: string, file: File, options: Parameters<Deck['put']>[3]) => unknown): void;
  /** The hub or the relay says no from now on; `undefined`: it does as usual again. */
  refuseTo(name: Hubs, error: Error | undefined): void;
  /** Why it has not answered on this visit; `undefined`: it has. */
  hubSays(why: Problem | undefined): void;
  set(id: DeckId, next: Change<Session>): void;
  setBox(id: DeckId, next: Change<Box>): void;
  setRelay(id: string, next: Change<SceneRelay>): void;
  drop(id: DeckId): void;
  add(session: Session): void;
  /** More of what this session's lol wrote. */
  push(session: DeckId, events: readonly LinkEvent[]): void;
  term(session: DeckId): TermSink | undefined;
  tick(ms: number): void;
  /** A refusal to throw from an answer. One a test makes itself is a stranger to the built deck. */
  readonly refuse: typeof relayError;
}

/** Events a session's page gets when it opens; a page of `session.earlier` is as long. */
const PAGE = 400;

export const fakeDeck = (scene: Scene): Stage => {
  const [sessions, setSessions] = createSignal<readonly Session[]>(scene.sessions);
  const [boxes, setBoxes] = createSignal<readonly Box[]>(scene.boxes);
  const [now, setNow] = createSignal(scene.now);
  const [hubWhy, setHubWhy] = createSignal<Problem>();
  const asked: Asked[] = [];
  const typed: string[] = [];
  const sizes: { session: DeckId; cols: number; rows: number }[] = [];
  const refusals: { [H in Hubs]?: Error | undefined } = {};
  const answers: Answers = {};
  const sinks = new Map<DeckId, Set<FollowSink>>();
  const watched = new Set<DeckId>();
  const terms = new Map<DeckId, TermSink>();
  const events = new Map<DeckId, readonly LinkEvent[]>(Object.entries(scene.events));

  const find = (id: DeckId): Session => {
    const found = sessions().find((each) => each.id === id);
    if (found === undefined) throw relayError({ code: 'not_found', message: 'It is not there.' });
    return found;
  };
  const patch = (id: DeckId, next: Change<Session>): void => {
    setSessions((all) =>
      all.map((each) => (each.id === id ? ({ ...each, ...next } as Session) : each)),
    );
  };
  const push = (id: DeckId, more: readonly LinkEvent[]): void => {
    events.set(id, [...(events.get(id) ?? []), ...more]);
    for (const sink of sinks.get(id) ?? []) sink.events({ from: 0, to: 0, events: more });
  };

  // What a relay does with the calls of the deck's own pages; `relays.ts` has the rest of them.
  const usual: Answers = {
    'box.dirs': ({ box }) => scene.dirs[box] ?? [],
    'box.clone': ({ repo }) => ({
      path: `/home/me/workspace/${repo}`,
      name: repo,
      branch: 'main',
      usedAt: now(),
    }),
    'provider.models': () => scene.models,
    'files.changed': ({ box, dir }) => changedIn(scene.dirs[box] ?? [], dir, scene.now),
    'repo.pr': ({ dir }) => pullIn(dir),
    'session.earlier': ({ session: id, before }) => {
      const from = Math.max(0, before - PAGE);
      return { from, events: (events.get(id) ?? []).slice(from, before) };
    },
    'session.say': ({ session: id, text }) => {
      push(id, [{ at: now(), t: 'say', text }]);
      patch(id, { state: 'working' });
      return null;
    },
    'session.start': (input) => {
      const [relay = '', at = ''] = input.box.split('/');
      const made = session(relay, `new-${asked.length}`, at, now(), {
        kind: input.kind,
        beside: input.beside ?? null,
        dir: input.dir,
        name: input.dir.split('/').slice(-2).join('/'),
        state: input.kind === 'shell' ? 'idle' : 'starting',
        goal: input.line ?? null,
        startedAt: now(),
        changedAt: now(),
      });
      setSessions((all) => [...all, made]);
      return made;
    },
    'session.resume': ({ session: id }) => {
      patch(id, { state: 'starting' });
      return { ...find(id), state: 'starting' };
    },
    'session.close': ({ session: id }) => {
      setSessions((all) => all.filter((each) => each.id !== id));
      return null;
    },
    'session.seen': ({ session: id }) => {
      patch(id, { unseen: false });
      return null;
    },
  };

  /** Twenty minutes that led to the figures of now. */
  const histories = new Map<DeckId, readonly Sample[]>(
    scene.boxes.flatMap(({ id, vitals: it }) => {
      if (it === undefined) return [];
      const samples = Array.from({ length: 120 }, (_, at): Sample => {
        const wave = Math.sin(at / 7) * 9 + Math.sin(at / 2.3) * 4;
        return {
          at: scene.now - (120 - at) * 10_000,
          cpu: Math.min(100, Math.max(1, it.cpu + wave)),
          mem: Math.min(100, Math.max(1, (it.mem.used / it.mem.total) * 100 + wave / 4)),
          rx: Math.max(0, it.net.rx * (1 + wave / 14)),
          tx: Math.max(0, it.net.tx * (1 - wave / 14)),
        };
      });
      return [[id, samples] as const];
    }),
  );

  const model = scene.joins ?? scene.relays[0];
  if (model === undefined) throw relayError({ code: 'invalid', message: 'A scene has a relay.' });
  const refusal = (): Error | undefined => refusals.join;
  const relays = fakeRelays({ relays: scene.relays, model, now, refusal, boxes, setBoxes });
  /** Written down, then refused or done. */
  const hub = async <T>(name: Hubs, at: string, input: unknown, run: () => Promise<T>) => {
    asked.push({ at, name, input });
    const no = refusals[name];
    if (no !== undefined) throw no;
    return run();
  };

  let put: Parameters<Stage['onPut']>[0] = () => undefined;
  const deck: Deck = {
    me: () => scene.me,
    ready: () => true,
    hubWhy,
    askHub: () => hub('hub', '', undefined, async () => undefined),
    ...relays.deck,
    join: (input) => {
      asked.push({ at: input.address, name: 'join', input });
      return relays.deck.join(input);
    },
    rename: (id, name) => hub('rename', id, name, () => relays.deck.rename(id, name)),
    leave: (id) => hub('leave', id, undefined, () => relays.deck.leave(id)),
    forget: () => undefined,
    distrust: () => void asked.push({ at: '', name: 'distrust', input: undefined }),
    boxIds: () =>
      boxes()
        .toSorted(byName)
        .map((each) => each.id),
    box: (id) => boxes().find((each) => each.id === id),
    vitals: (id) => boxes().find((each) => each.id === id)?.vitals,
    history: (id) => histories.get(id) ?? [],
    loadHistory: async () => undefined,
    watch: (id) => {
      watched.add(id);
      return () => void watched.delete(id);
    },
    look: () => () => undefined,
    sessionIds: (at) =>
      sessions()
        .filter((each) => each.beside === null && (at === undefined || each.box === at))
        .toSorted((a, b) => Number(a.kind === 'shell') - Number(b.kind === 'shell'))
        .map((each) => each.id),
    session: (id) => sessions().find((each) => each.id === id),
    beside: (id) =>
      sessions()
        .filter((each) => each.beside === id)
        .map((each) => each.id),
    needs: () =>
      sessions()
        .filter((each) => ['asking', 'blocked'].includes(each.state) || each.unseen)
        .map((each) => each.id),
    call: async (at, name, input) => {
      asked.push({ at, name, input });
      const run = (answers[name] ?? relays.answers[name] ?? usual[name]) as
        | ((input: unknown, at: string) => unknown)
        | undefined;
      return (await (run === undefined ? null : run(input, at))) as never;
    },
    follow: (id, sink) => {
      const all = events.get(id) ?? [];
      const from = Math.max(0, all.length - PAGE);
      const mine = sinks.get(id) ?? new Set();
      mine.add(sink);
      sinks.set(id, mine);
      let left = false;
      // As over a wire: never before the page that asked has drawn.
      queueMicrotask(() => {
        if (left) return;
        sink.start(from, scene.todo[id] ?? []);
        sink.events({ from, to: all.length, events: all.slice(from) });
      });
      return () => {
        left = true;
        mine.delete(sink);
      };
    },
    terminal: (id, { cols, rows }, sink) => {
      terms.set(id, sink);
      sizes.push({ session: id, cols, rows });
      sink.open();
      return {
        write: (data) =>
          typed.push(typeof data === 'string' ? data : new TextDecoder().decode(data)),
        size: (cols, rows) => sizes.push({ session: id, cols, rows }),
        close: () => terms.delete(id),
      };
    },
    upload: async (_, file, options) => {
      if (options?.signal?.aborted) {
        throw relayError({ code: 'cancelled', message: 'It was given up.' });
      }
      options?.onProgress?.(file.size);
      return `.lol-uploads/${file.name}`;
    },
    put: async (at, path, file, options) => {
      const seen = options?.seen;
      asked.push({ at, name: 'put', input: { path, ...(seen !== undefined && { seen }) } });
      await put(path, file, options);
      return path;
    },
    now,
  };

  return {
    deck,
    asked,
    typed,
    watched: () => [...watched],
    sizes,
    refuseTo: (name, error) => {
      refusals[name] = error;
    },
    hubSays: (why) => void setHubWhy(why),
    setRelay: relays.set,
    answer: (name, run) => {
      (answers as Record<string, unknown>)[name] = run;
    },
    onPut: (run) => {
      put = run;
    },
    usual: (name) => {
      const run = relays.answers[name] ?? usual[name];
      if (run === undefined) {
        throw relayError({
          code: 'invalid',
          message: `The stage has no answer of its own to ${name}.`,
        });
      }
      return run as Answer<typeof name>;
    },
    set: patch,
    setBox: (id, next) =>
      setBoxes((all) => all.map((each) => (each.id === id ? ({ ...each, ...next } as Box) : each))),
    drop: (id) => setSessions((all) => all.filter((each) => each.id !== id)),
    add: (made) => setSessions((all) => [...all, made]),
    push,
    term: (id) => terms.get(id),
    tick: (ms) => setNow((was) => was + ms),
    refuse: relayError,
  };
};
