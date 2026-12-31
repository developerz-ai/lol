// The tree as the rows one sees, from top to bottom: one flat list, so that a key, a drag and a
// reader's own list of rows all mean the same row.
import type { Problem } from '@web/protocol';
import { type Mark, type Marks, type Row, rowsOf } from '../marks';
import { inFolder } from '../paths';
import type { Folder } from './folders';

interface Placed {
  /** From 0. */
  readonly level: number;
}

/** What the arrows walk. */
export interface Item extends Placed {
  readonly kind: 'dir' | 'file';
  /** Of a chain of folders the last one, whose content stands under it. */
  readonly path: string;
  /** The first of them: that one is unfolded, and one folder more or less makes it no other row. */
  readonly top: string;
  /** `src/main/java` where each holds nothing but the next one. */
  readonly name: string;
  readonly isOpen: boolean;
  readonly isGone: boolean;
  readonly mark: Mark | undefined;
  /** Its place among those of its folder, from 1, and how many they are. */
  readonly at: number;
  readonly of: number;
}

export type TreeRow =
  | Item
  /** Where the name of a new one is typed, or in place of the row that gets another. */
  | (Placed & { readonly kind: 'field'; readonly dir: string; readonly path?: string | undefined })
  | (Placed & { readonly kind: 'note'; readonly dir: string; readonly says: 'empty' | 'more' })
  | (Placed & { readonly kind: 'trouble'; readonly dir: string; readonly why: Problem });

/** Where the field for a name is. `path`: of what is called otherwise. */
export interface FieldAt {
  readonly dir: string;
  readonly path?: string | undefined;
}

export interface Shown {
  readonly rows: readonly TreeRow[];
  /** The folders whose content is in them, if only as the name of a chain, and is on the server. */
  readonly dirs: readonly string[];
  /** Those among them that git alone knows of. */
  readonly gone: readonly string[];
}

export interface TreeOf {
  readonly dir: string;
  readonly folder: (dir: string) => Folder;
  readonly unfolded: ReadonlySet<string>;
  readonly marks: Marks;
  readonly field?: FieldAt | undefined;
}

const NOTHING = { entries: [], more: false } as const;

export const isItem = (row: TreeRow | undefined): row is Item =>
  row?.kind === 'dir' || row?.kind === 'file';

/** The same row through every change of what stands in it. */
export const keyOf = (row: TreeRow): string => {
  if (isItem(row)) return `${row.kind} ${row.top}`;
  return row.kind === 'field' ? 'field' : `${row.kind} ${row.dir}`;
};

/** Longer than anybody's: a link that leads back up has no end. */
const MOST_CHAIN = 20;

export const shownIn = (tree: TreeOf): Shown => {
  const rows: TreeRow[] = [];
  const dirs: string[] = [];
  const gone: string[] = [];
  const { field, marks } = tree;
  const inside = (dir: string, isGone: boolean): readonly Row[] => {
    const list = isGone ? NOTHING : tree.folder(dir).list;
    return list === undefined ? [] : rowsOf(dir, list, marks);
  };
  /** The folder in `dir` that is all there is in it. */
  const onlyIn = (dir: string, isGone: boolean): Row | undefined => {
    const { list } = tree.folder(dir);
    // A new one will stand beside it; one that is called otherwise is the only one all the same.
    const isJoined = field?.dir === dir && field.path === undefined;
    if ((list === undefined && !isGone) || list?.more === true || isJoined) return;
    const [only, ...others] = inside(dir, isGone);
    return only?.kind === 'dir' && others.length === 0 ? only : undefined;
  };
  const walk = (dir: string, level: number, isGone: boolean): void => {
    (isGone ? gone : dirs).push(dir);
    const { list, why } = tree.folder(dir);
    if (why !== undefined && !isGone) rows.push({ kind: 'trouble', dir, level, why });
    if (field?.dir === dir && field.path === undefined) rows.push({ kind: 'field', dir, level });
    const own = inside(dir, isGone);
    own.forEach((row, index) => {
      const top = inFolder(dir, row.name);
      let [path, name, lost] = [top, row.name, row.isGone];
      if (row.kind === 'dir') {
        for (let step = 0; step < MOST_CHAIN; step += 1) {
          const only = onlyIn(path, lost);
          if (only === undefined) break;
          // Its row is named by what is in it, folded or not.
          (lost ? gone : dirs).push(path);
          path = inFolder(path, only.name);
          name = `${name}/${only.name}`;
          lost = only.isGone;
        }
      }
      if (field?.path === path) {
        rows.push({ kind: 'field', dir: field.dir, path, level });
        return;
      }
      const isOpen = row.kind === 'dir' && tree.unfolded.has(top);
      rows.push({
        ...{ kind: row.kind, path, top, name, level, isOpen, isGone: lost },
        ...{ mark: marks.get(path), at: index + 1, of: own.length },
      });
      if (isOpen) walk(path, level + 1, lost);
    });
    if (list === undefined || why !== undefined || isGone) return;
    if (list.more) rows.push({ kind: 'note', dir, level, says: 'more' });
    else if (own.length === 0 && field?.dir !== dir) {
      rows.push({ kind: 'note', dir, level, says: 'empty' });
    }
  };
  walk(tree.dir, 0, false);
  return { rows, dirs, gone };
};
