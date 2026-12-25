// Files on their way to the server. Each ends as an `@path` in the text, or says why not.
import type { Problem } from '@web/protocol';
import { type Accessor, createSignal, onCleanup } from 'solid-js';
import { problemOf } from '../store/error';
import type { Deck, DeckId } from '../store/types';

export interface Upload {
  readonly id: number;
  readonly name: string;
  readonly size: number;
  /** Bytes that arrived. */
  readonly sent: number;
  readonly why?: Problem | undefined;
}

export interface Uploads {
  readonly all: Accessor<readonly Upload[]>;
  /** One is still on its way. */
  readonly busy: () => boolean;
  add(files: readonly File[]): void;
  /** Gives it up, or takes a failed one off the list. */
  drop(id: number): void;
}

export const createUploads = (
  deck: Pick<Deck, 'upload'>,
  session: DeckId,
  done: (path: string) => void,
): Uploads => {
  const [all, setAll] = createSignal<readonly Upload[]>([]);
  const running = new Map<number, AbortController>();
  let last = 0;
  onCleanup(() => {
    for (const each of running.values()) each.abort();
  });

  const patch = (id: number, next: Partial<Upload>): void => {
    setAll((list) => list.map((each) => (each.id === id ? { ...each, ...next } : each)));
  };
  const remove = (id: number): void => {
    setAll((list) => list.filter((each) => each.id !== id));
  };

  const send = async (file: File): Promise<void> => {
    last += 1;
    const id = last;
    const stop = new AbortController();
    running.set(id, stop);
    setAll((list) => [...list, { id, name: file.name, size: file.size, sent: 0 }]);
    try {
      const path = await deck.upload(session, file, {
        signal: stop.signal,
        onProgress: (sent) => patch(id, { sent }),
      });
      if (!stop.signal.aborted) done(path);
      remove(id);
    } catch (error) {
      if (stop.signal.aborted) remove(id);
      else patch(id, { why: problemOf(error) });
    } finally {
      running.delete(id);
    }
  };

  return {
    all,
    busy: () => all().some((each) => each.why === undefined),
    add: (files) => {
      for (const file of files) void send(file);
    },
    drop: (id) => {
      running.get(id)?.abort();
      remove(id);
    },
  };
};
