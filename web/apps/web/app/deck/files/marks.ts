// What git says of a file, for the tree: a file has its own state, and a folder that of what is
// somewhere in it, so that one sees from above where the work is.
import type { ChangedFile } from '@web/protocol';

export interface Mark {
  readonly state: ChangedFile['state'];
  /** Of a folder: how many in it are not as they were. */
  readonly inside?: number;
}

/** By path. */
export type Marks = ReadonlyMap<string, Mark>;

export const marksOf = (files: readonly ChangedFile[]): Marks => {
  const marks = new Map<string, Mark>();
  for (const { path, state } of files) {
    marks.set(path, { state });
    for (let end = path.lastIndexOf('/'); end > 0; end = path.lastIndexOf('/', end - 1)) {
      const dir = path.slice(0, end);
      const was = marks.get(dir);
      // With nothing but new files in it a folder is new; what is gone from it has changed it.
      const isNew = state === 'new' && (was?.state ?? 'new') === 'new';
      marks.set(dir, { state: isNew ? 'new' : 'changed', inside: (was?.inside ?? 0) + 1 });
    }
  }
  return marks;
};
