// The tree without its markup: its rows, the one that has the keys, the field for a name, and what
// is done with a row. What is on the server is read as folders are opened, and kept true.
import { createEffect, createMemo, createSignal, untrack } from 'solid-js';
import type { Repos } from '../../git/repos';
import type { Deck, DeckId } from '../../store/types';
import type { Names } from '../names';
import { above, between, inFolder, isIn, isUnder, nameOf } from '../paths';
import type { ReposHere } from '../repos-here';
import type { FilesState } from '../window-state';
import { createDeeds, type DeedsOf } from './deeds';
import { createFolders } from './folders';
import { keepFresh } from './fresh';
import { type FieldAt, type Item, isItem, shownIn } from './rows';

/** A name that is typed: of something new, or another one for what is at `path`. */
export interface Naming extends FieldAt {
  readonly kind: 'dir' | 'file';
}

export interface TreeModelOf {
  readonly deck: Pick<Deck, 'call'>;
  readonly box: DeckId;
  readonly repos: Pick<Repos, 'touched'>;
  readonly here: ReposHere;
  readonly state: FilesState;
  readonly names: Pick<Names, 'forget'>;
  readonly unsavedAt: DeedsOf['unsavedAt'];
}

/** All folders that this row stands for: more than one in a chain. */
const foldersOf = ({ top, path }: Item): readonly string[] =>
  top === path ? [top] : [top, ...between(top, path), path];

export const createTreeModel = (of: TreeModelOf) => {
  const { deck, box, repos, here, state, names, unsavedAt } = of;
  const folders = createFolders(deck, box, here.found);
  const [field, setField] = createSignal<Naming>();
  const shown = createMemo(() =>
    shownIn({
      dir: state.dir(),
      folder: folders.of,
      unfolded: state.unfolded(),
      marks: here.marks(),
      field: field(),
    }),
  );
  const dirs = createMemo(() => shown().dirs, {
    equals: (a, b) => a.length === b.length && a.every((dir, at) => dir === b[at]),
  });
  createEffect(shown, ({ rows, dirs: open, gone }) => {
    for (const dir of gone) folders.forget(dir);
    void folders.open(open);
    // Should something come beside one of a chain, all of it stays as open as it looks.
    const inChains = rows.flatMap((row) => (isItem(row) && row.isOpen ? foldersOf(row) : []));
    const isUnfolded = untrack(state.unfolded);
    const others = inChains.filter((dir) => !isUnfolded.has(dir));
    if (others.length > 0) state.unfold(others);
  });
  keepFresh({ told: here.told, marks: here.marks, dirs, folders, onStir: names.forget });
  const deeds = createDeeds({
    ...{ deck, box, state, folders, names, repos, here, unsavedAt },
    dirs: () => untrack(dirs),
  });

  const items = createMemo(() => shown().rows.filter(isItem));
  /** The row of what is at this path: one of a chain has that of the whole chain. */
  const itemAt = (path: string | undefined): Item | undefined =>
    path === undefined
      ? undefined
      : items().find((each) => isIn(each.top, path) && isIn(path, each.path));
  /** The row somebody was on. */
  const [active, setActive] = createSignal<string>();
  /** The one that Tab leads to. */
  const stop = createMemo(() => itemAt(active()) ?? itemAt(state.open()) ?? items()[0]);

  const toggle = (item: Item, isOpen: boolean): void =>
    isOpen ? state.unfold(foldersOf(item)) : state.fold(foldersOf(item));
  /** The row that has the keys once this one is gone. */
  const beside = (path: string): string | undefined => {
    const all = untrack(items);
    const at = all.findIndex((each) => isIn(path, each.path));
    const isLeft = (each: Item): boolean => !isIn(path, each.path);
    return (all.slice(at + 1).find(isLeft) ?? all.slice(0, Math.max(0, at)).at(-1))?.top;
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
    itemAt,
    stop,
    setActive,
    toggle,
    foldAll: (): void => {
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
    /** Does what the field was for; it rejects with why not, and the field stays. */
    name: async ({ kind, path: was }: Naming, path: string): Promise<void> => {
      if (was === undefined) await deeds.make(path, kind);
      else if (was !== path) await deeds.move(was, path);
      const isNew = was === undefined;
      const own = isNew && kind === 'dir' ? [path] : [];
      const way = [...between(untrack(state.dir), path), ...own];
      state.unfold(way);
      // The field stays until its row is there, or there would be neither for a moment.
      await folders.open(way);
      setActive(path);
      setField(undefined);
      if (isNew && kind === 'file') state.show(path, { isKept: true, keys: 'file' });
    },
    /** Where the row is once it is dropped here; `undefined`: nowhere else than it is, or in itself. */
    landing: (item: Item, dir: string): string | undefined =>
      above(item.path) === dir || isIn(item.path, dir)
        ? undefined
        : inFolder(dir, nameOf(item.path)),
  };
};

export type TreeModel = ReturnType<typeof createTreeModel>;
