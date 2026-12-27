// What git says of a file, for the tree: a file has its own state, and a folder that of what is
// somewhere in it, so that one sees from above where the work is.
import type { ChangedFile, FileEntry, FileList } from '@web/protocol';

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

/** Git says that some of these are not there any more. */
export const areOld = (dir: string, entries: readonly FileEntry[], marks: Marks): boolean =>
  entries.some(({ name }) => {
    const mark = marks.get(`${dir === '/' ? '' : dir}/${name}`);
    return mark?.state === 'gone' || mark?.isLost === true;
  });

export interface Row extends Pick<FileEntry, 'name' | 'kind'> {
  readonly isGone: boolean;
}

const byName = new Intl.Collator('en', { numeric: true, sensitivity: 'base' });

/**
 * The rows of a folder: what is in it, and what git knows of it that is not in the list, as it is
 * gone or the list was too long (`more`).
 */
export const rowsOf = (
  dir: string,
  { entries, more }: Pick<FileList, 'entries' | 'more'>,
  marks: Marks,
): readonly Row[] => {
  // What git keeps for itself is nothing to read, and nothing to change by hand.
  const here = entries.filter(({ name }) => name !== '.git');
  const names = new Set(here.map(({ name }) => name));
  const under = dir === '/' ? '/' : `${dir}/`;
  const others = [...marks].flatMap(([path, mark]): readonly Row[] => {
    const name = path.slice(under.length);
    if (!path.startsWith(under) || name.includes('/') || names.has(name)) return [];
    const kind = mark.inside === undefined ? 'file' : 'dir';
    return [{ name, kind, isGone: mark.state === 'gone' || (mark.isLost === true && !more) }];
  });
  const rows = here.map(({ name, kind }): Row => ({ name, kind, isGone: false }));
  if (others.length === 0) return rows;
  return [...rows, ...others].sort(
    (a, b) => a.kind.localeCompare(b.kind) || byName.compare(a.name, b.name),
  );
};
