// What somebody does with the files of a server here: makes one, calls it otherwise, throws it away.
// Whatever knew it by its name before follows: its tab, what was typed in it, the
// folders that are unfolded.
import type { ChangedFile } from '@web/protocol';
import { untrack } from 'solid-js';
import type { Repos } from '../../git/repos';
import { problemOf, relayError } from '../../store/error';
import type { Deck, DeckId } from '../../store/types';
import { draftOf, keepDraft, saved, unsavedOn } from '../drafts';
import type { Names } from '../names';
import { above, isIn, isUnder, movedPath } from '../paths';
import { texts } from '../places';
import type { ReposHere } from '../repos-here';
import type { FilesState } from '../window-state';
import type { Folders } from './folders';

export interface DeedsOf {
  readonly deck: Pick<Deck, 'call' | 'put'>;
  readonly box: DeckId;
  readonly state: Pick<FilesState, 'moved' | 'gone'>;
  readonly folders: Folders;
  readonly names: Pick<Names, 'forget'>;
  readonly repos: Pick<Repos, 'touched'>;
  readonly here: Pick<ReposHere, 'around'>;
  /** The folders whose content is in sight. */
  readonly dirs: () => readonly string[];
  /** In words: something was typed and not saved in a file that had this name. */
  readonly unsavedAt: (path: string) => string;
}

/** Another one is there than somebody was asked about, and nothing was done to it. */
export const isOther = (error: unknown): boolean => problemOf(error).code === 'changed';

/** Each rejects with what the relay says, and then nothing has changed here either. */
export const createDeeds = (of: DeedsOf) => {
  const { deck, box, state, folders, names, repos, here, dirs, unsavedAt } = of;
  /** Of each of these the folder that is in sight and nearest to it is read again. */
  const after = async (paths: readonly string[]): Promise<void> => {
    names.forget();
    repos.touched(box, paths);
    const near = paths.flatMap(
      (path) =>
        dirs()
          .filter((dir) => isUnder(dir, path))
          .toSorted((a, b) => b.length - a.length)[0] ?? [],
    );
    await folders.again(new Set(near));
  };
  const drafts = (path: string): readonly string[] =>
    unsavedOn(box).filter((each) => isIn(path, each));
  /** The server has none of that name any more, and this page has the only text of it. */
  const guard = (path: string): void => {
    const [other] = drafts(path);
    if (other !== undefined) throw relayError({ code: 'exists', message: unsavedAt(other) });
  };
  /** A save that is on its way would write a file of that name once more. */
  const quiet = async (path: string): Promise<void> => {
    await Promise.all([path, ...drafts(path)].map((each) => saved(box, each)));
  };
  /** Refused for what is there by now, what is in sight here is old. */
  const orLook = async (path: string, work: Promise<unknown>): Promise<void> => {
    try {
      await work;
    } catch (error) {
      if (isOther(error) || problemOf(error).code === 'not_found') await after([path]);
      throw error;
    }
  };
  return {
    /** What was typed in it, or somewhere in this folder, and not saved. */
    drafts,
    /** `onMade`: it is there, and the folder it is in is still to be read again. */
    make: async (path: string, kind: 'dir' | 'file', onMade?: () => void): Promise<void> => {
      if (kind === 'file') guard(path);
      await deck.call(box, 'files.make', { box, path, kind });
      onMade?.();
      await after([path]);
    },
    /**
     * Which file has this name now, for `put`; `undefined` where none has. What is on its way from here
     * is waited for, or it would be another one a moment later.
     */
    seenAt: async (path: string): Promise<string | undefined> => {
      await quiet(path);
      try {
        return (await deck.call(box, 'files.bytes', { box, path, at: 0, length: 0 })).stamp;
      } catch (error) {
        if (problemOf(error).code === 'not_found') return undefined;
        throw error;
      }
    },
    /** A file of this device, over one that is there only where somebody has said so of that one. */
    put: async (path: string, file: File, options: Parameters<Deck['put']>[3]): Promise<void> => {
      await quiet(path);
      await deck.put(box, path, file, options);
      await after([path]);
    },
    move: async (from: string, to: string): Promise<void> => {
      guard(to);
      await quiet(from);
      await deck.call(box, 'files.move', { box, from, to });
      for (const path of drafts(from)) {
        const now = movedPath(path, from, to);
        // Typed there since: both stay, this one under the name it had.
        if (draftOf(box, now) !== undefined) continue;
        keepDraft(box, now, draftOf(box, path));
        keepDraft(box, path, undefined);
      }
      texts.move(box, from, to);
      folders.move(from, to);
      state.moved(from, to);
      await after([from, to]);
    },
    /** `kind`, and when it was written where git says so: of what somebody was asked about. */
    remove: async (path: string, kind: 'dir' | 'file', seen?: number): Promise<void> => {
      await quiet(path);
      const asked = { box, path, kind, ...(seen !== undefined && { seen }) };
      await orLook(path, deck.call(box, 'files.delete', asked));
      for (const each of drafts(path)) keepDraft(box, each, undefined);
      texts.move(box, path, undefined);
      folders.move(path, undefined);
      state.gone(path);
      await after([path]);
    },
    /** What git says of this file now, and not a few seconds ago. */
    changeOf: async (path: string): Promise<ChangedFile | undefined> => {
      const dir = untrack(() => here.around(path)?.dir) ?? above(path);
      const { files } = await deck.call(box, 'files.changed', { box, dir });
      return files.find((each) => each.path === path);
    },
  };
};

export type Deeds = ReturnType<typeof createDeeds>;
