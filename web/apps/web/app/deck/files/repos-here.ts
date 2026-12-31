// The repositories in the tree of the files window: the one its folder is in, and each that is found
// deeper in it. What git says of all of them together colours the tree; each is a list of its own
// beside it.
import type { ChangedFile } from '@web/protocol';
import { type Accessor, createEffect, createMemo, createSignal, onCleanup } from 'solid-js';
import type { Repos, Said } from '../git/repos';
import type { DeckId } from '../store/types';
import { marksOf } from './marks';
import { isIn } from './paths';

export interface Told {
  /** The folder it was asked for. */
  readonly dir: string;
  /** Of the repository; that folder, where nobody says. */
  readonly root: string;
  readonly said: Said;
}

export const createReposHere = (repos: Repos, box: DeckId, dir: Accessor<string>) => {
  const [found, setFound] = createSignal<readonly string[]>([]);
  const dirs = createMemo((): readonly string[] => [...new Set([dir(), ...found()])]);
  const held = new Map<string, () => void>();
  createEffect(dirs, (now) => {
    for (const [each, release] of [...held]) {
      if (now.includes(each)) continue;
      release();
      held.delete(each);
    }
    for (const each of now) if (!held.has(each)) held.set(each, repos.hold(box, each));
  });
  onCleanup(() => {
    for (const release of held.values()) release();
  });
  const told = createMemo((): readonly Told[] =>
    dirs().flatMap((each) => {
      const said = repos.said(box, each);
      return said === undefined ? [] : [{ dir: each, root: said.repo?.root ?? each, said }];
    }),
  );
  const files = createMemo(
    (): ReadonlyMap<string, ChangedFile> =>
      new Map(told().flatMap(({ said }) => said.files.map((file) => [file.path, file] as const))),
  );
  return {
    /** This folder in the tree is a repository. */
    found: (repo: string): void => {
      setFound((was) => (was.includes(repo) ? was : [...was, repo]));
    },
    told,
    /** Each repository once, also when it was asked for by two of its folders. */
    repos: createMemo((): readonly Told[] =>
      told().filter((one, at, all) => all.findIndex(({ root }) => root === one.root) === at),
    ),
    files,
    marks: createMemo(() => marksOf([...files().values()])),
    /** The one that a file or folder is in, the nearest where one is in another. */
    around: (path: string): Told | undefined =>
      told()
        .filter(({ root }) => isIn(root, path))
        .toSorted((a, b) => b.root.length - a.root.length)[0],
  };
};

export type ReposHere = ReturnType<typeof createReposHere>;
