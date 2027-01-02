// The tree without its markup: its rows, the one that has the keys, the field for a name, and what
// is done with a row. What is on the server is read as folders are opened, and kept true.
import { EMPTY_STAMP } from '@web/protocol';
import { createEffect, createMemo, createSignal, untrack } from 'solid-js';
import type { Repos } from '../../git/repos';
import type { Deck, DeckId } from '../../store/types';
import { type Draft, draftOf, keepDraft } from '../drafts';
import type { Names } from '../names';
import { above, between, inFolder, isIn, isUnder, nameOf } from '../paths';
import { texts } from '../places';
import type { ReposHere } from '../repos-here';
import type { FilesState } from '../window-state';
import { createArrivals } from './arrivals';
import { createDeeds, type DeedsOf } from './deeds';
import { createFolders } from './folders';
import { keepFresh } from './fresh';
import { type FieldAt, type Item, isItem, type Shown, shownIn } from './rows';

/** A name that is typed: of something new, or another one for what is at `path`. */
export interface Naming extends FieldAt {
  readonly kind: 'dir' | 'file';
}

/** While the server is asked for what a name was typed for. */
export interface Waiting {
  /** What is typed by now in a new file. */
  readonly early: string;
  /** The keys are where the name was typed: who has gone on is not called back. */
  readonly isHere: boolean;
}

export interface TreeModelOf {
  readonly deck: Pick<Deck, 'call' | 'put'>;
  readonly box: DeckId;
  readonly repos: Pick<Repos, 'touched'>;
  readonly here: ReposHere;
  readonly state: FilesState;
  readonly names: Pick<Names, 'forget'>;
  readonly unsavedAt: DeedsOf['unsavedAt'];
}

/** Deeper than anybody's folders that hold nothing but one more: a link back up has no end. */
const MOST_DEEP = 20;

export const createTreeModel = (of: TreeModelOf) => {
  const { deck, box, repos, here, state, names, unsavedAt } = of;
  const folders = createFolders(deck, box, here.found);
  const [field, setField] = createSignal<Naming>();
  const arrivals = createArrivals((path, file, options) => deeds.put(path, file, options));
  const shown = createMemo((before?: Shown) =>
    shownIn(
      {
        dir: state.dir(),
        folder: folders.of,
        unfolded: state.unfolded(),
        marks: here.marks(),
        files: here.files(),
        field: field(),
        arrivals: arrivals.all(),
      },
      before,
    ),
  );
  const dirs = createMemo(() => shown().dirs, {
    equals: (a, b) => a.length === b.length && a.every((dir, at) => dir === b[at]),
  });
  /**
   * Opened by a hand, and not read yet, with how much deeper that may still go: a folder that holds
   * one more folder alone opens that as well, down to where there is a choice.
   */
  const opening = new Map<string, number>();
  const goDown = ({ dirs: open, gone, alone }: Shown): void => {
    const way: string[] = [];
    for (const [dir, deep] of [...opening]) {
      const isThere = gone.includes(dir) || open.includes(dir);
      const { list, why } = untrack(() => folders.of(dir));
      if (!isThere || (list === undefined && why === undefined && !gone.includes(dir))) continue;
      opening.delete(dir);
      const only = deep > 0 ? alone.get(dir) : undefined;
      if (only === undefined) continue;
      way.push(only);
      opening.set(only, deep - 1);
    }
    if (way.length > 0) state.unfold(way);
  };
  createEffect(shown, (now) => {
    for (const dir of now.gone) folders.forget(dir);
    void folders.open(now.dirs);
    goDown(now);
  });
  keepFresh({ told: here.told, marks: here.marks, dirs, folders, onStir: names.forget });
  const deeds = createDeeds({
    ...{ deck, box, state, folders, names, repos, here, unsavedAt },
    dirs: () => untrack(dirs),
  });

  const items = createMemo(() => shown().rows.filter(isItem));
  const byPath = createMemo(() => new Map(items().map((each) => [each.path, each])));
  const itemAt = (path: string | undefined): Item | undefined =>
    path === undefined ? undefined : byPath().get(path);
  /** The row somebody was on. */
  const [active, setActive] = createSignal<string>();
  /** The one that Tab leads to. */
  const stop = createMemo(() => itemAt(active()) ?? itemAt(state.open()) ?? items()[0]);

  const toggle = ({ path }: Item, isOpen: boolean): void => {
    if (isOpen) {
      opening.set(path, MOST_DEEP);
      state.unfold([path]);
      return;
    }
    for (const dir of opening.keys()) if (isIn(path, dir)) opening.delete(dir);
    // What was opened with it goes with it. What somebody has opened further down is there again.
    const { alone } = untrack(shown);
    const way = [path];
    for (let dir = alone.get(path); dir !== undefined; dir = alone.get(dir)) way.push(dir);
    state.fold(way);
  };
  /** The row that has the keys once this one is gone. */
  const beside = (path: string): string | undefined => {
    const all = untrack(items);
    const at = all.findIndex((each) => isIn(path, each.path));
    const isLeft = (each: Item): boolean => !isIn(path, each.path);
    return (all.slice(at + 1).find(isLeft) ?? all.slice(0, Math.max(0, at)).at(-1))?.path;
  };
  return {
    folders,
    shown,
    deeds: {
      ...deeds,
      remove: async (path: string, kind: 'dir' | 'file', seen?: number): Promise<void> => {
        const next = beside(path);
        await deeds.remove(path, kind, seen);
        setActive(next);
      },
    },
    /** Brings a file into this folder, which is open then; as `Arrivals.bring` has it. */
    bring: async (dir: string, file: File, seen: string | undefined): Promise<boolean> => {
      const top = untrack(state.dir);
      if (dir !== top) state.unfold([...between(top, dir), dir]);
      const isThere = await arrivals.bring(dir, file, seen);
      if (isThere) setActive(inFolder(dir, file.name));
      return isThere;
    },
    giveUp: arrivals.drop,
    itemAt,
    stop,
    setActive,
    toggle,
    /** Where something new goes by a key: into the folder somebody is on, or beside that file. */
    nearest: (): string => {
      const item = untrack(() => itemAt(active()));
      if (item === undefined) return untrack(state.dir);
      return item.kind === 'dir' && !item.isGone ? item.path : above(item.path);
    },
    foldAll: (): void => {
      opening.clear();
      const { dir: top, unfolded } = untrack(state.place);
      state.fold(unfolded.filter((dir) => isUnder(top, dir)));
    },
    field,
    /** A field in this folder, for the name of a new one. */
    begin: (kind: Naming['kind'], dir: string): void => {
      const top = untrack(state.dir);
      state.unfold(dir === top ? [] : [...between(top, dir), dir]);
      setField({ kind, dir });
    },
    rename: ({ kind, path }: Item): void => {
      setField({ kind, dir: above(path), path });
    },
    leave: (): void => {
      setField(undefined);
    },
    /**
     * Does what the field was for; it rejects with why not, and the field stays. A new file stands
     * open as soon as it is there, and has the keys; whether they are for the tree.
     */
    name: async (now: Naming, path: string, waiting: () => Waiting): Promise<boolean> => {
      const { kind, path: was } = now;
      const isNew = was === undefined;
      const made: Draft = { text: '', ends: '\n', stamp: EMPTY_STAMP };
      const keepEarly = (): void => {
        const { early: text } = waiting();
        if (text !== '') keepDraft(box, path, { ...made, text });
      };
      const write = (): void => {
        texts.keep(box, path, made);
        keepEarly();
        // Else it is in the tree, and what was typed is listed as not saved. One that is in front
        // already is drawn anew, or that would not be in it.
        if (waiting().isHere || untrack(state.open) === path)
          state.show(path, { isKept: true, keys: 'file', isNew: true });
      };
      try {
        if (isNew) await deeds.make(path, kind, kind === 'file' ? write : undefined);
        else if (was !== path) await deeds.move(was, path);
      } catch (error) {
        // No field has it any more: it is listed as not saved, too.
        if (untrack(field) !== now && draftOf(box, path) === undefined) keepEarly();
        throw error;
      }
      const own = isNew && kind === 'dir' ? [path] : [];
      const way = [...between(untrack(state.dir), path), ...own];
      state.unfold(way);
      // The field stays until its row is there, or there would be neither for a moment.
      await folders.open(way);
      // By then it can be the one for the next name.
      if (untrack(field) !== now) return false;
      setActive(path);
      setField(undefined);
      return !isNew || kind === 'dir';
    },
    /** Where the row is once it is dropped here; `undefined`: nowhere else than it is, or in itself. */
    landing: (item: Item, dir: string): string | undefined =>
      above(item.path) === dir || isIn(item.path, dir)
        ? undefined
        : inFolder(dir, nameOf(item.path)),
  };
};

export type TreeModel = ReturnType<typeof createTreeModel>;
