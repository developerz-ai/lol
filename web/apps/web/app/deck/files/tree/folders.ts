// What the folders of a server hold, as far as somebody has them open. Each is read when it is
// opened, and again when something in it may have changed. What was read before stays in sight
// until then, so that nothing jumps under the hand.
import type { FileList, Problem } from '@web/protocol';
import { createSignal } from 'solid-js';
import { equal } from '../../session/equal';
import { problemOf } from '../../store/error';
import type { Deck, DeckId } from '../../store/types';
import { above, isIn, movedPath } from '../paths';
import { lists } from '../places';

export interface Folder {
  /** `undefined`: not read yet. */
  readonly list?: FileList | undefined;
  /** Why it could not be read the last time. */
  readonly why?: Problem | undefined;
}

export interface Folders {
  of(dir: string): Folder;
  /** Those that this window has not read yet; answers when they are. */
  open(dirs: readonly string[]): Promise<void>;
  /** Answers when each of them has been read after this call. */
  again(dirs: Iterable<string>): Promise<void>;
  /** Should a folder that is gone come back, it is read once more. */
  forget(dir: string): void;
  /** This one is called otherwise now, with all in it; without `now` it is gone. */
  move(was: string, now: string | undefined): void;
}

/** A window that is looked at again has many: they do not hold up what somebody types meanwhile. */
const AT_ONCE = 4;
const NOTHING: Folder = {};

export const createFolders = (
  deck: Pick<Deck, 'call'>,
  box: DeckId,
  /** This one holds a repository. */
  onRepo: (dir: string) => void,
): Folders => {
  const [all, setAll] = createSignal<ReadonlyMap<string, Folder>>(new Map());
  /** Beside the signal, which tells what was set a moment ago only once it is drawn. */
  let now = all();
  const asked = new Set<string>();
  /** The reads that have not begun, by folder: who asks for one of those shares it. */
  const due = new Map<string, Promise<void>>();
  const waiting: (() => void)[] = [];
  let busy = 0;
  /** Of each folder the last read that has begun: only what was said to that counts. */
  const turns = new Map<string, number>();

  const of = (dir: string): Folder => {
    const list = lists.of(box, dir);
    return all().get(dir) ?? (list === undefined ? NOTHING : { list });
  };
  const tell = (next: ReadonlyMap<string, Folder>): void => {
    now = next;
    setAll(next);
  };
  const ask = async (dir: string): Promise<void> => {
    const turn = (turns.get(dir) ?? 0) + 1;
    turns.set(dir, turn);
    const hear = (next: Folder): void => {
      if (!equal(now.get(dir), next)) tell(new Map(now).set(dir, next));
    };
    try {
      const list = await deck.call(box, 'files.list', { box, dir });
      if (turns.get(dir) !== turn) return;
      lists.keep(box, dir, list);
      hear({ list });
      if (list.entries.some(({ name }) => name === '.git')) onRepo(dir);
    } catch (error) {
      if (turns.get(dir) !== turn) return;
      const why = problemOf(error);
      if (why.code !== 'not_found') {
        hear({ list: now.get(dir)?.list ?? lists.of(box, dir), why });
        return;
      }
      lists.move(box, dir, undefined);
      hear({ why });
      // The folder it was in still has a row for it.
      if (asked.has(above(dir)) && dir !== '/') void read(above(dir));
    }
  };
  const goOn = (): void => {
    while (busy < AT_ONCE) {
      const begin = waiting.shift();
      if (begin === undefined) return;
      busy += 1;
      begin();
    }
  };
  const read = (dir: string): Promise<void> => {
    asked.add(dir);
    const known = due.get(dir);
    if (known !== undefined) return known;
    const { promise, resolve } = Promise.withResolvers<void>();
    due.set(dir, promise);
    waiting.push(() => {
      due.delete(dir);
      void ask(dir).then(() => {
        resolve();
        busy -= 1;
        goOn();
      });
    });
    // A moment later: one change is told by git and by the tree, and each asks for the folder.
    queueMicrotask(goOn);
    return promise;
  };
  return {
    of,
    open: async (dirs) => {
      await Promise.all(dirs.filter((dir) => !asked.has(dir)).map(read));
    },
    again: async (dirs) => {
      await Promise.all([...dirs].map(read));
    },
    forget: (dir) => {
      asked.delete(dir);
    },
    move: (was, to) => {
      const isMoved = (dir: string): boolean =>
        isIn(was, dir) || (to !== undefined && isIn(to, dir));
      // What is still on its way was said of what had that name before.
      for (const [dir, turn] of turns) if (isMoved(dir)) turns.set(dir, turn + 1);
      lists.move(box, was, to);
      const next = new Map<string, Folder>();
      for (const [dir, folder] of now) {
        if (!isIn(was, dir)) next.set(dir, folder);
        else if (to !== undefined) next.set(movedPath(dir, was, to), folder);
      }
      for (const dir of [...asked]) if (isMoved(dir)) asked.delete(dir);
      tell(next);
    },
  };
};
