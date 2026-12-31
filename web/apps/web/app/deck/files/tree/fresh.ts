// Others work in these folders. Which of the open ones may hold something else by now follows from
// what git says; where git says nothing, somebody who looks at the window again wants to know.
import { type Accessor, createEffect, onSettled, untrack } from 'solid-js';
import { apart, type Marks, stirred } from '../marks';
import { isIn } from '../paths';
import type { Told } from '../repos-here';
import type { Folders } from './folders';

export interface FreshOf {
  readonly told: Accessor<readonly Told[]>;
  readonly marks: Accessor<Marks>;
  /** The folders whose content is in sight. */
  readonly dirs: Accessor<readonly string[]>;
  readonly folders: Folders;
  /** Names have come or gone. */
  readonly onStir: () => void;
  readonly now?: () => number;
}

/** A window that gets the focus tells it twice, and a hand goes to and fro. */
const APART_MS = 3000;

/**
 * Where names may have come or gone, by what git said before and says now; `undefined`: nowhere, a
 * file at most was written again.
 */
export const stirredBy = (was: Told, now: Told): ((dir: string) => boolean) | undefined => {
  const [before, after] = [was.said, now.said];
  // Another commit, another branch: any file may be another one.
  if (before.repo?.commit !== after.repo?.commit || before.repo?.branch !== after.repo?.branch) {
    return (dir) => isIn(now.root, dir);
  }
  const names = stirred(before.files, after.files);
  return names.size === 0 ? undefined : (dir) => names.has(dir);
};

export const keepFresh = (of: FreshOf): void => {
  const { folders } = of;
  let last: ReadonlyMap<string, Told> = new Map();
  /** What git and the list of a folder did not agree on when it was read once more: once is enough. */
  const checked = new Map<string, string>();
  createEffect(
    () => {
      const dirs = of.dirs();
      const marks = of.marks();
      const doubts = dirs.map((dir) => {
        const { list } = folders.of(dir);
        return [dir, list === undefined ? '' : apart(dir, list, marks).join('/')] as const;
      });
      return { told: of.told(), dirs, doubts };
    },
    ({ told, dirs, doubts }) => {
      const old = new Set<string>();
      for (const now of told) {
        const was = last.get(now.dir);
        if (was === undefined || was.said === now.said) continue;
        const isStirred = stirredBy(was, now);
        if (isStirred === undefined) continue;
        for (const dir of dirs) if (isStirred(dir)) old.add(dir);
        of.onStir();
      }
      last = new Map(told.map((each) => [each.dir, each]));
      for (const [dir, doubt] of doubts) {
        if (doubt !== '' && checked.get(dir) !== doubt) old.add(dir);
        checked.set(dir, doubt);
      }
      if (old.size > 0) void folders.again(old);
    },
  );
  const now = of.now ?? (() => performance.now());
  let lookedAt = now();
  const look = (): void => {
    if (document.visibilityState !== 'visible' || now() - lookedAt < APART_MS) return;
    lookedAt = now();
    void folders.again(untrack(of.dirs));
  };
  onSettled(() => {
    window.addEventListener('focus', look);
    document.addEventListener('visibilitychange', look);
    return () => {
      window.removeEventListener('focus', look);
      document.removeEventListener('visibilitychange', look);
    };
  });
};
