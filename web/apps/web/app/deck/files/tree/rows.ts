// The tree as the rows one sees, from top to bottom: one flat list, so that a key, a drag and a
// reader's own list of rows all mean the same row.
import type { ChangedFile, Problem } from '@web/protocol';
import { asShown } from '../../parts/from-relay';
import { equal } from '../../session/equal';
import { type Mark, type Marks, type Row, rowsOf } from '../marks';
import { above, inFolder } from '../paths';
import type { Arrival } from './arrivals';
import type { Folder } from './folders';

interface Placed {
  /** From 0. */
  readonly level: number;
}

/** What the arrows walk. */
export interface Item extends Placed {
  readonly kind: 'dir' | 'file';
  readonly path: string;
  /** As it is drawn. */
  readonly name: string;
  readonly isOpen: boolean;
  readonly isGone: boolean;
  readonly mark: Mark | undefined;
  /** What git says of the file itself. */
  readonly change: ChangedFile | undefined;
  /** Its place among those of its folder, from 1, and how many they are. */
  readonly at: number;
  readonly of: number;
}

export type TreeRow =
  | Item
  /** Where the name of a new one is typed, or in place of the row that gets another. */
  | (Placed & { readonly kind: 'field'; readonly dir: string; readonly path?: string | undefined })
  /** A file that is on its way here. */
  | (Placed & { readonly kind: 'arrival'; readonly dir: string; readonly of: Arrival })
  | (Placed & { readonly kind: 'note'; readonly dir: string; readonly says: 'empty' | 'more' })
  | (Placed & { readonly kind: 'trouble'; readonly dir: string; readonly why: Problem });

/** Where the field for a name is. `path`: of what is called otherwise. */
export interface FieldAt {
  readonly dir: string;
  readonly path?: string | undefined;
}

export interface Shown {
  readonly rows: readonly TreeRow[];
  /** The folders whose content is in them, and is on the server. */
  readonly dirs: readonly string[];
  /** Those among them that git alone knows of. */
  readonly gone: readonly string[];
  /** Of the folders that are open those with nothing but one more folder in them: which one. */
  readonly alone: ReadonlyMap<string, string>;
}

export interface TreeOf {
  readonly dir: string;
  readonly folder: (dir: string) => Folder;
  readonly unfolded: ReadonlySet<string>;
  readonly marks: Marks;
  readonly files?: ReadonlyMap<string, ChangedFile> | undefined;
  readonly field?: FieldAt | undefined;
  readonly arrivals?: readonly Arrival[] | undefined;
}

const NOTHING = { entries: [], more: false } as const;

export const isItem = (row: TreeRow | undefined): row is Item =>
  row?.kind === 'dir' || row?.kind === 'file';

/** The same row through every change of what stands in it. */
export const keyOf = (row: TreeRow): string => {
  if (isItem(row)) return `${row.kind} ${row.path}`;
  if (row.kind === 'arrival') return `arrival ${row.of.id}`;
  return row.kind === 'field' ? 'field' : `${row.kind} ${row.dir}`;
};

/**
 * Git is asked every few seconds and says the same. A row that is as it was in `before` is the same
 * object, and nothing of it is drawn again: there can be thousands.
 */
export const shownIn = (tree: TreeOf, before?: Shown): Shown => {
  const known = new Map(before?.rows.map((row) => [keyOf(row), row]));
  const rows: TreeRow[] = [];
  const add = (row: TreeRow): void => {
    const was = known.get(keyOf(row));
    rows.push(was !== undefined && equal(was, row) ? was : row);
  };
  const dirs: string[] = [];
  const gone: string[] = [];
  const { field, marks } = tree;
  const alone = new Map<string, string>();
  const inside = (dir: string, isGone: boolean): readonly Row[] => {
    const list = isGone ? NOTHING : tree.folder(dir).list;
    return list === undefined ? [] : rowsOf(dir, list, marks);
  };
  const walk = (dir: string, level: number, isGone: boolean): void => {
    (isGone ? gone : dirs).push(dir);
    const { list, why } = tree.folder(dir);
    if (why !== undefined && !isGone) add({ kind: 'trouble', dir, level, why });
    const isJoined = field?.dir === dir && field.path === undefined;
    if (isJoined) add({ kind: 'field', dir, level });
    const coming = tree.arrivals?.filter((each) => each.dir === dir) ?? [];
    for (const each of coming) add({ kind: 'arrival', dir, level, of: each });
    const own = inside(dir, isGone);
    const [only] = own;
    if (own.length === 1 && only?.kind === 'dir' && list?.more !== true && !isJoined) {
      alone.set(dir, inFolder(dir, only.name));
    }
    own.forEach((row, index) => {
      const path = inFolder(dir, row.name);
      if (field?.path === path) {
        add({ kind: 'field', dir: field.dir, path, level });
        return;
      }
      const isOpen = row.kind === 'dir' && tree.unfolded.has(path);
      add({
        ...{ kind: row.kind, path, name: asShown(row.name), level, isOpen, isGone: row.isGone },
        ...{ mark: marks.get(path), change: tree.files?.get(path) },
        ...{ at: index + 1, of: own.length },
      });
      if (isOpen) walk(path, level + 1, row.isGone);
    });
    if (list === undefined || why !== undefined || isGone) return;
    if (list.more) add({ kind: 'note', dir, level, says: 'more' });
    else if (own.length === 0 && field?.dir !== dir && coming.length === 0) {
      add({ kind: 'note', dir, level, says: 'empty' });
    }
  };
  walk(tree.dir, 0, false);
  return { rows, dirs, gone, alone };
};

/** Rows that are laid out together. */
export interface Group {
  readonly key: string;
  readonly rows: readonly TreeRow[];
}

const TOGETHER = 100;

/**
 * By the folder they are in and their place in it, so that one that is opened or closed cuts a group
 * or joins two, and all others stay what they are.
 */
export const groupsOf = (rows: readonly TreeRow[]): readonly Group[] => {
  const groups: { readonly key: string; readonly rows: TreeRow[] }[] = [];
  const blocks = new Map<string, number>();
  const cuts = new Map<string, number>();
  let last: string | undefined;
  for (const row of rows) {
    const dir = isItem(row) ? above(row.path) : row.dir;
    const block = isItem(row) ? Math.floor((row.at - 1) / TOGETHER) : (blocks.get(dir) ?? 0);
    blocks.set(dir, block);
    const place = `${block} ${dir}`;
    if (place !== last) {
      const cut = cuts.get(place) ?? 0;
      cuts.set(place, cut + 1);
      groups.push({ key: `${cut} ${place}`, rows: [] });
      last = place;
    }
    groups.at(-1)?.rows.push(row);
  }
  return groups;
};
