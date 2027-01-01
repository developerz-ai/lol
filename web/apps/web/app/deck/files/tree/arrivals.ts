// Files that are dropped on a folder, on their way there: one after the other, as a phone's line has
// room for one. Each has a row in its folder until it is there, or was given up.
import { type Accessor, createSignal, onCleanup } from 'solid-js';
import type { Sending } from '../../store/types';
import { inFolder } from '../paths';

export interface Arrival {
  readonly id: number;
  readonly dir: string;
  readonly name: string;
  readonly size: number;
  /** Bytes that are there. */
  readonly sent: number;
}

export interface Arrivals {
  readonly all: Accessor<readonly Arrival[]>;
  /** Answers once it is there, `false` when somebody gave it up; rejects with why it can not be. */
  bring(dir: string, file: File, isOver: boolean): Promise<boolean>;
  /** Gives it up. */
  drop(id: number): void;
}

type Put = (
  path: string,
  file: File,
  options: Sending & { readonly isOver: boolean },
) => Promise<void>;

export const createArrivals = (put: Put): Arrivals => {
  const [all, setAll] = createSignal<readonly Arrival[]>([]);
  const running = new Map<number, AbortController>();
  let last = 0;
  let before: Promise<unknown> = Promise.resolve();
  onCleanup(() => {
    for (const each of running.values()) each.abort();
  });
  const remove = (id: number): void => {
    running.delete(id);
    setAll((list) => list.filter((each) => each.id !== id));
  };
  return {
    all,
    bring: async (dir, file, isOver) => {
      last += 1;
      const id = last;
      const stop = new AbortController();
      running.set(id, stop);
      setAll((list) => [...list, { id, dir, name: file.name, size: file.size, sent: 0 }]);
      const isSent = before.then(async () => {
        if (stop.signal.aborted) return false;
        try {
          await put(inFolder(dir, file.name), file, {
            isOver,
            signal: stop.signal,
            onProgress: (sent) =>
              setAll((list) => list.map((each) => (each.id === id ? { ...each, sent } : each))),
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
