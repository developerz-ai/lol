// Files that are dropped on a folder, on their way there: one after the other, as a phone's line has
// room for one. Each has a row in its folder until it is there, or was given up.
import { type Accessor, createMemo, createSignal, onCleanup } from 'solid-js';
import type { Sending } from '../../store/types';
import { inFolder } from '../paths';

export interface Arrival {
  readonly id: number;
  readonly dir: string;
  readonly name: string;
  readonly size: number;
  /** Bytes that are there: read by its own row alone, as a tree can have thousands. */
  readonly sent: Accessor<number>;
}

export interface Arrivals {
  /** By the folder they go to. */
  readonly all: Accessor<ReadonlyMap<string, readonly Arrival[]>>;
  /**
   * Answers once it is there, `false` when somebody gave it up; rejects with why it can not be.
   * `seen`: the file of that name that it takes the place of, as `Deck.put` has it.
   */
  bring(dir: string, file: File, seen: string | undefined): Promise<boolean>;
  /** Gives it up. */
  drop(id: number): void;
}

type Put = (
  path: string,
  file: File,
  options: Sending & { readonly seen: string | undefined },
) => Promise<void>;

export const createArrivals = (put: Put): Arrivals => {
  const [list, setList] = createSignal<readonly Arrival[]>([]);
  const all = createMemo(() => {
    const dirs = new Map<string, Arrival[]>();
    for (const each of list()) {
      const group = dirs.get(each.dir);
      if (group === undefined) dirs.set(each.dir, [each]);
      else group.push(each);
    }
    return dirs;
  });
  const running = new Map<number, AbortController>();
  let last = 0;
  let before: Promise<unknown> = Promise.resolve();
  onCleanup(() => {
    for (const each of running.values()) each.abort();
  });
  const remove = (id: number): void => {
    running.delete(id);
    setList((was) => was.filter((each) => each.id !== id));
  };
  return {
    all,
    bring: async (dir, file, seen) => {
      last += 1;
      const id = last;
      const stop = new AbortController();
      running.set(id, stop);
      const [sent, setSent] = createSignal(0);
      setList((was) => [...was, { id, dir, name: file.name, size: file.size, sent }]);
      const isSent = before.then(async () => {
        if (stop.signal.aborted) return false;
        try {
          await put(inFolder(dir, file.name), file, {
            seen,
            signal: stop.signal,
            onProgress: (now) => void setSent(now),
          });
          return true;
        } catch (error) {
          if (stop.signal.aborted) return false;
          throw error;
        } finally {
          remove(id);
        }
      });
      before = isSent.catch(() => undefined);
      return isSent;
    },
    drop: (id) => {
      running.get(id)?.abort();
      remove(id);
    },
  };
};
