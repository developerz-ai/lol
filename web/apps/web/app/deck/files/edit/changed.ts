// How a file that is open differs from the last commit, with what is typed in it: for the marks at
// its lines, the figures in its head and the view of the changes.
import type { ChangedFile } from '@web/protocol';
import { createMemo } from 'solid-js';
import { type Hunk, hunksOf, linesOf } from '../diff/hunks';
import type { Before } from './before';
import type { Count } from './file-head';

export interface Changed {
  /** The text of the last commit, where it has one. */
  readonly was: () => string | undefined;
  readonly hunks: () => readonly Hunk[];
  readonly count: () => Count | undefined;
  /** Whether there is something to look at. While nobody knows yet, git has said so. */
  readonly isAny: () => boolean;
  /** Nobody knows yet, and is about to. */
  readonly isComing: () => boolean;
}

const countOf = (hunks: readonly Hunk[]): Count => ({
  added: hunks.reduce((sum, { now: [from, to] }) => sum + to - from, 0),
  removed: hunks.reduce((sum, { was: [from, to] }) => sum + to - from, 0),
});

export const createChanged = (file: {
  readonly before: Before;
  /** `undefined` until it is read. */
  readonly text: () => string | undefined;
  /** Only a part of it is here: it is compared with nothing. */
  readonly isPart: () => boolean;
  readonly change: () => ChangedFile | undefined;
  readonly root: () => string | undefined;
}): Changed => {
  const { before } = file;
  const was = createMemo((): string | undefined => before.text() ?? undefined);
  const hunks = createMemo((): readonly Hunk[] => {
    const [then, now] = [was(), file.text()];
    return then === undefined || now === undefined || file.isPart() ? [] : hunksOf(then, now);
  });
  /** All of it: then no line has a mark, as each would. */
  const isNew = (): boolean => before.text() === null && file.change() !== undefined;
  const count = createMemo((): Count | undefined => {
    if (file.isPart()) return undefined;
    const all = isNew()
      ? { added: linesOf(file.text() ?? '').length, removed: 0 }
      : countOf(hunks());
    return all.added + all.removed === 0 ? undefined : all;
  });
  return {
    ...{ was, hunks, count },
    isAny: createMemo((): boolean => {
      if (before.isNever() || file.isPart()) return false;
      if (before.text() !== undefined && file.text() !== undefined) return count() !== undefined;
      // An older relay does not say where the repository is, and has nothing to compare with.
      return file.change() !== undefined && file.root() !== undefined;
    }),
    isComing: () =>
      file.change() !== undefined && before.text() === undefined && before.why() === undefined,
  };
};
