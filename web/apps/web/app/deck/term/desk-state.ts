// The panes of one page while it is open: which there are, which has the keys, and what splitting,
// closing and dragging does to them. The arithmetic is in `split.ts` and `desk.ts`; here is what
// changes, and when. Nothing of the DOM.
import { createEffect, createMemo, createSignal, onCleanup, untrack } from 'solid-js';
import { sameList } from '../store/table';
import type { DeckId } from '../store/types';
import { type Desk, keepDesk, nextTo, type PaneId, readDesk, settled, tabOf } from './desk';
import {
  beyond,
  grown,
  only,
  panesOf,
  renamed,
  resized,
  type Side,
  split,
  type Tree,
  type Way,
} from './split';

export interface DeskInput {
  /** The task, or the server, whose page this is. */
  readonly of: DeckId;
  /** The panes there are, as the relay has them. */
  readonly listed: () => readonly PaneId[];
  /** The one the address names. */
  readonly asked: () => PaneId;
  readonly go: (pane: PaneId) => void;
  /** The last one went. */
  readonly empty: () => void;
  /** Starts a shell in the folder that `like` is in; answers its id. */
  readonly start: (like: PaneId) => Promise<DeckId>;
  /** What was typed at the place `fresh` is for the shell `made`; without one it is for nobody. */
  readonly typed: (fresh: PaneId, made?: DeckId) => void;
  /** Ends a shell on its server. */
  readonly end: (pane: DeckId) => Promise<unknown>;
  readonly fail: (error: unknown) => void;
  readonly store: () => Pick<Storage, 'getItem' | 'setItem'>;
}

export interface DeskState {
  tabs(): Desk;
  /** The pane with the keys. */
  front(): PaneId | undefined;
  /** The tab it is in. */
  tab(): Tree | undefined;
  /** A pane of the tab in front was used last, or this is its first: where one comes back to. */
  lastIn(tab: Tree): PaneId;
  enter(pane: PaneId): void;
  /** A shell is on its way. */
  busy(): boolean;
  /** One that has no terminal yet, only its place. */
  isComing(pane: PaneId): boolean;
  split(way: Way): Promise<void>;
  /** A new shell in the place of one that broke. */
  anew(pane: PaneId): Promise<void>;
  /** Broke: the relay takes it off its list, here it stays until somebody has read why. */
  broke(pane: PaneId): void;
  /** Off this page at once, and ended on its server where it is not over yet. */
  /** Off the page at once; done when the server has answered. */
  close(pane: PaneId): Promise<unknown> | undefined;
  move(to: Side): PaneId | undefined;
  grow(by: 1 | -1): void;
  /** Moves a line of the tab in front; kept once `done`. */
  drag(path: string, at: number, done: boolean): void;
}

/** One press of the key, as a share of the two halves. */
const STEP = 0.05;

const added = <T>(all: ReadonlySet<T>, one: T): ReadonlySet<T> => new Set([...all, one]);
const removed = <T>(all: ReadonlySet<T>, one: T): ReadonlySet<T> =>
  new Set([...all].filter((each) => each !== one));

/** Of the places that wait for a shell, on all pages: each has a name of its own. */
let count = 0;

export const createDesk = (input: DeskInput): DeskState => {
  const { of, store } = input;
  /** As somebody made them; what is gone by now is still in there, and tells who its neighbour was. */
  const [kept, setKept] = createSignal<Desk>(untrack(() => readDesk(store, of)));
  /** Not to be seen here any more, and maybe still on the relay's list. */
  const [closed, setClosed] = createSignal<ReadonlySet<PaneId>>(new Set());
  const [broken, setBroken] = createSignal<ReadonlySet<PaneId>>(new Set());
  /** `known`: what was there before. A shell that is not is the one that is coming. */
  const [coming, setComing] = createSignal<
    { readonly pane: PaneId; readonly known: ReadonlySet<PaneId> } | undefined
  >();
  const [ahead, setAhead] = createSignal<PaneId | undefined>();
  let starting = false;
  /** Without the place that waits for a shell: only this page knows of it, and only for now. */
  let sure = (desk: Desk): Desk => desk;
  let gone = false;
  onCleanup(() => {
    gone = true;
  });
  /** What was in front, the latest last. */
  let before: readonly PaneId[] = [];
  const seen = new Set<PaneId>();

  const there = createMemo(
    (): readonly PaneId[] => {
      const next = coming();
      const listed = input.listed().filter((pane) => next === undefined || next.known.has(pane));
      const all = [...new Set([...listed, ...broken()])].filter((pane) => !closed().has(pane));
      return next === undefined ? all : [...all, next.pane];
    },
    { equals: sameList },
  );
  const tabs = createMemo(() => settled(kept(), there()));
  const front = createMemo((): PaneId | undefined => {
    const wanted = ahead() ?? input.asked();
    const now = new Set(there());
    return now.has(wanted) ? wanted : nextTo(kept(), wanted, now, before);
  });
  const tab = createMemo(() => {
    const pane = front();
    return pane === undefined ? undefined : tabOf(tabs(), pane);
  });

  createEffect(
    () => ({ pane: front(), all: there(), asked: input.asked(), ahead: ahead() }),
    ({ pane, all, asked, ahead }) => {
      const left = seen.has(asked) && !all.includes(asked);
      for (const each of all) seen.add(each);
      if (pane === undefined) {
        // Not while the list is still to come.
        if (left) input.empty();
        return;
      }
      before = [...before.filter((each) => each !== pane && all.includes(each)), pane];
      // The address follows. A link to one that has not been here yet may only be early.
      if (left && ahead === undefined) enter(pane);
    },
  );

  /** Of the tab in front. */
  const change = (to: (tree: Tree) => Tree, done: boolean): void => {
    const now = untrack(tab);
    const next = untrack(tabs).map((each) => (each === now ? to(each) : each));
    setKept(next);
    if (done) keepDesk(store, of, sure(next));
  };

  const enter = (pane: PaneId): void => {
    // It has no address yet.
    if (untrack(coming)?.pane === pane) {
      setAhead(pane);
      return;
    }
    setAhead(undefined);
    if (untrack(input.asked) !== pane) input.go(pane);
  };

  /**
   * Puts a new shell where `place` says: its place at once, the terminal when it is there. `old` is
   * the one it comes in place of.
   */
  const begin = async (
    like: PaneId,
    place: (tree: Tree, fresh: PaneId) => Tree,
    old?: PaneId,
  ): Promise<void> => {
    if (starting) return;
    starting = true;
    count += 1;
    const fresh = `new:${count}`;
    sure = (desk) =>
      desk
        .map((tree) =>
          old === undefined ? only(tree, (pane) => pane !== fresh) : renamed(tree, fresh, old),
        )
        .filter((tree) => tree !== undefined);
    setKept(untrack(tabs).map((tree) => place(tree, fresh)));
    if (old !== undefined) setClosed((all) => added(all, old));
    setComing({ pane: fresh, known: new Set(untrack(input.listed)) });
    setAhead(fresh);
    try {
      const made = await input.start(like);
      // Somebody who left the page is not called back, and finds it here.
      input.typed(fresh, gone ? undefined : made);
      const next = untrack(kept).map((tree) => renamed(tree, fresh, made));
      setKept(next);
      keepDesk(store, of, next);
      setComing(undefined);
      if (!gone && untrack(ahead) === fresh) enter(made);
      if (old !== undefined) void close(old);
    } catch (error) {
      input.typed(fresh);
      setKept(sure(untrack(kept)));
      if (old !== undefined) setClosed((all) => removed(all, old));
      setComing(undefined);
      if (untrack(ahead) === fresh) setAhead(undefined);
      input.fail(error);
    } finally {
      starting = false;
    }
  };

  const close = (pane: PaneId): Promise<unknown> | undefined => {
    setClosed((all) => added(all, pane));
    if (!untrack(input.listed).includes(pane)) return undefined;
    return input.end(pane).catch((error: unknown) => {
      // It is still there, so it is here again.
      setClosed((all) => removed(all, pane));
      input.fail(error);
    });
  };

  return {
    tabs,
    front,
    tab,
    lastIn: (tree) => {
      const panes = panesOf(tree);
      return before.findLast((pane) => panes.includes(pane)) ?? panes[0] ?? '';
    },
    enter,
    busy: () => coming() !== undefined,
    isComing: (pane) => coming()?.pane === pane,
    split: async (way) => {
      const from = untrack(front);
      if (from === undefined) return;
      await begin(from, (tree, fresh) => split(tree, from, way, fresh));
    },
    anew: (pane) => begin(pane, (tree, fresh) => renamed(tree, pane, fresh), pane),
    broke: (pane) => {
      setBroken((all) => added(all, pane));
    },
    close,
    move: (to) => {
      const from = untrack(front);
      const now = untrack(tab);
      const next = from === undefined || now === undefined ? undefined : beyond(now, from, to);
      if (next !== undefined) enter(next);
      return next;
    },
    grow: (by) => {
      const pane = untrack(front);
      if (pane !== undefined) change((tree) => grown(tree, pane, by * STEP), true);
    },
    drag: (path, at, done) => change((tree) => resized(tree, path, at), done),
  };
};
