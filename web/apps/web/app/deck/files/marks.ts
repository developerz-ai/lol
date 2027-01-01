// What git says of a file, for the tree: a file has its own state, and a folder that of what is
// somewhere in it, so that one sees from above where the work is.
import type { ChangedFile, FileEntry, FileList } from '@web/protocol';
import { above, inFolder, nameOf } from './paths';

export interface Mark {
  readonly state: ChangedFile['state'];
  /** Of a folder: how many in it are not as they were. */
  readonly inside?: number;
  /** Of a folder: every one of them is gone. */
  readonly isLost?: boolean;
}

/** By path. */
export type Marks = ReadonlyMap<string, Mark>;

/** A file in two of them, as of a folder and of the repository it is in, counts once. */
export const marksOf = (files: readonly ChangedFile[]): Marks => {
  const marks = new Map<string, Mark>();
  for (const [path, state] of new Map(files.map((file) => [file.path, file.state]))) {
    marks.set(path, { state });
    for (let end = path.lastIndexOf('/'); end > 0; end = path.lastIndexOf('/', end - 1)) {
      const dir = path.slice(0, end);
      const was = marks.get(dir);
      // With nothing but new files in it a folder is new; what is gone from it has changed it.
      const isNew = state === 'new' && (was?.state ?? 'new') === 'new';
      marks.set(dir, {
        state: isNew ? 'new' : 'changed',
        inside: (was?.inside ?? 0) + 1,
        isLost: state === 'gone' && (was?.isLost ?? true),
      });
    }
  }
  return marks;
};

const folders = new WeakMap<Marks, ReadonlyMap<string, readonly string[]>>();
/** What git knows of straight in each folder: asked for each one that is open, with every answer. */
const byFolder = (marks: Marks): ReadonlyMap<string, readonly string[]> => {
  const known = folders.get(marks);
  if (known !== undefined) return known;
  const made = new Map<string, string[]>();
  for (const path of marks.keys()) {
    const dir = above(path);
    const others = made.get(dir);
    if (others === undefined) made.set(dir, [path]);
    else others.push(path);
  }
  folders.set(marks, made);
  return made;
};

type Listed = Pick<FileList, 'entries' | 'more'>;

const isGone = (mark: Mark | undefined): boolean => mark?.state === 'gone' || mark?.isLost === true;

/** What git and this list do not agree on: one of the two is older than the other. */
export const apart = (dir: string, { entries, more }: Listed, marks: Marks): readonly string[] => {
  const names = new Set(entries.map(({ name }) => name));
  return (byFolder(marks).get(dir) ?? [])
    .map(nameOf)
    .filter((name) => (isGone(marks.get(inFolder(dir, name))) ? names.has(name) : !names.has(name)))
    .filter((name) => !more || names.has(name));
};

/**
 * The folders that may hold other names than before, by what git says now and said then: what has
 * come, went, or was committed since. A file that was only written again moves nothing.
 */
export const stirred = (
  was: readonly ChangedFile[],
  now: readonly ChangedFile[],
): ReadonlySet<string> => {
  const line = ({ path, state }: ChangedFile): string => `${state}\n${path}`;
  const before = new Set(was.map(line));
  const after = new Set(now.map(line));
  const others = [
    ...was.filter((each) => !after.has(line(each))),
    ...now.filter((each) => !before.has(line(each))),
  ];
  const dirs = new Set<string>();
  for (const { path } of others) {
    // A file can bring its folder along, and that the one above.
    for (let dir = above(path); !dirs.has(dir); dir = above(dir)) dirs.add(dir);
  }
  return dirs;
};

export interface Row extends Pick<FileEntry, 'name' | 'kind'> {
  readonly isGone: boolean;
}

const names = new Intl.Collator('en', { numeric: true, sensitivity: 'base' });
const byName = (a: Row, b: Row): number =>
  a.kind.localeCompare(b.kind) || names.compare(a.name, b.name);

const sorted = new WeakMap<Listed['entries'], readonly Row[]>();
/** What is in a folder, in one order wherever its list comes from: once for each list. */
const listed = (entries: Listed['entries']): readonly Row[] => {
  const known = sorted.get(entries);
  if (known !== undefined) return known;
  const rows = entries
    // What git keeps for itself is nothing to read, and nothing to change by hand.
    .filter(({ name }) => name !== '.git')
    .map(({ name, kind }): Row => ({ name, kind, isGone: false }))
    .sort(byName);
  sorted.set(entries, rows);
  return rows;
};

/**
 * The rows of a folder: what is in it, and what git knows of it that is not in the list, as it is
 * gone or the list was too long (`more`).
 */
export const rowsOf = (dir: string, { entries, more }: Listed, marks: Marks): readonly Row[] => {
  const here = listed(entries);
  const known = new Set(here.map(({ name }) => name));
  const others = (byFolder(marks).get(dir) ?? []).flatMap((path): readonly Row[] => {
    const name = nameOf(path);
    const mark = marks.get(path);
    if (mark === undefined || known.has(name)) return [];
    const kind = mark.inside === undefined ? 'file' : 'dir';
    return [{ name, kind, isGone: mark.state === 'gone' || (mark.isLost === true && !more) }];
  });
  return others.length === 0 ? here : [...here, ...others].sort(byName);
};
