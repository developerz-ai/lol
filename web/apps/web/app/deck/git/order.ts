// The order in which changed files are shown, and walked from one to the next.
import type { ChangedFile } from '@web/protocol';

const byName = new Intl.Collator('en', { numeric: true, sensitivity: 'base' });

/**
 * What only a person can settle first, then by path: files of a folder stand together, and a row
 * stays where it is when an agent writes another file.
 */
export const inOrder = (files: readonly ChangedFile[]): readonly ChangedFile[] =>
  files.toSorted(
    (a, b) =>
      Number(b.isConflict === true) - Number(a.isConflict === true) ||
      byName.compare(a.name, b.name),
  );
