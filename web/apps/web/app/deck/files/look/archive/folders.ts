// The names in an archive as folders. A name is one line of any length, with as many folders in it as
// it likes, so nothing is made of it before somebody opens the folder it is in.
import { asSeen } from '../../../parts/from-relay';
import type { Item } from './held';

interface Placed {
  readonly item: Item;
  readonly path: string;
}

/** What is in one, and where in their paths the names begin that stand in it. */
export interface Folder {
  readonly inside: readonly Placed[];
  readonly at: number;
}

export interface FolderRow {
  readonly name: string;
  readonly folder: Folder;
}
export interface FileRow {
  readonly name: string;
  readonly item: Item;
}

const NAMELESS = '�';

/** `./a//b` is `a/b`. What leads out of the archive is shown as it is: that is worth to be seen. */
const pathOf = ({ name, is }: Item): string => {
  const parts = name.split('/').filter((part, at) => part !== '.' && (part !== '' || at === 0));
  const path = parts.join('/');
  if (is === 'folder') return parts.length === 0 ? '' : `${path}/`;
  return path || NAMELESS;
};

export const top = (items: readonly Item[]): Folder => ({
  inside: items.map((item) => ({ item, path: pathOf(item) })),
  at: 0,
});

const split = ({ inside, at }: Folder) => {
  const folders = new Map<string, Placed[]>();
  const files: Placed[] = [];
  for (const each of inside) {
    const end = each.path.indexOf('/', at);
    // One without a name is the folder itself, which many archives have as well.
    if (end < 0 && at < each.path.length) files.push(each);
    if (end < 0) continue;
    const name = each.path.slice(at, end);
    const known = folders.get(name);
    if (known === undefined) folders.set(name, [each]);
    else known.push(each);
  }
  return { folders, files };
};

/** More digits than that are no number. */
const DIGITS = 16;
/** Of a name. Those that are alike for longer stay as the archive has them. */
const MOST_COMPARED = 500;
/** `a10` after `a9`, `É` beside `e`. A collator does it too, and for 50,000 names it takes a third of a second. */
const keyOf = (name: string): string =>
  name
    .slice(0, MOST_COMPARED)
    .toLowerCase()
    .normalize('NFD')
    .replace(/\d+/g, (digits) => digits.padStart(DIGITS, '0'));

const sorted = <T extends { readonly name: string }>(rows: readonly T[]): readonly T[] =>
  rows
    .map((row) => ({ row, key: keyOf(row.name) }))
    .sort((one, other) => (one.key < other.key ? -1 : Number(one.key > other.key)))
    .map(({ row }) => row);

/** Folders first. */
export const rowsIn = (folder: Folder): readonly (FolderRow | FileRow)[] => {
  const { folders, files } = split(folder);
  return [
    ...sorted(
      [...folders].map(([name, inside]) => ({
        name,
        folder: { inside, at: folder.at + name.length + 1 },
      })),
    ),
    ...sorted(files.map(({ item, path }) => ({ name: path.slice(folder.at), item }))),
  ];
};

/** A folder with nothing in it but one other is one row with it: `src/main/java`. */
export const joined = ({ name, folder }: FolderRow): FolderRow => {
  let here = folder;
  for (;;) {
    const { folders, files } = split(here);
    const [only] = folders;
    if (only === undefined || folders.size > 1 || files.length > 0) break;
    const [more, inside] = only;
    here = { inside, at: here.at + more.length + 1 };
  }
  const [first] = here.inside;
  const from = folder.at - name.length - 1;
  // From the root of a server on: its name is nothing.
  return { name: first?.path.slice(from, here.at - 1) || '/', folder: here };
};

/** Longer than any place there is for it. */
const MOST_SHOWN = 200;
/** A name as it is shown: nothing unseen in it, and of a very long one its two ends. */
export const shownName = (name: string): string => {
  const seen = asSeen(name) || NAMELESS;
  if (seen.length <= MOST_SHOWN) return seen;
  return `${seen.slice(0, MOST_SHOWN / 2)}…${seen.slice(-MOST_SHOWN / 2)}`;
};
