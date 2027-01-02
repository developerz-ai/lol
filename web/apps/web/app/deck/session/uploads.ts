// Files on their way to the server of a task. They go on when its page is left: each ends as an
// `@path` in what is written to lol there, or says why not.
import type { Problem } from '@web/protocol';
import { type Accessor, createSignal } from 'solid-js';
import { problemOf, relayError } from '../store/error';
import type { Deck, DeckId } from '../store/types';
import { readDraft, withPath, writeDraft } from './compose';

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
  /** The field of that task is in view and takes the paths itself. Returns how to stop. */
  into(field: (path: string) => void): () => void;
}

const tasks = new Map<DeckId, Uploads>();

/** Those of one task, whoever has its page open. `fail` tells it where that is not in view. */
export const uploadsOf = (
  deck: Pick<Deck, 'upload' | 'session'>,
  session: DeckId,
  fail: (error: unknown) => void,
): Uploads => {
  const known = tasks.get(session);
  if (known !== undefined) return known;
  const store = (): Storage => localStorage;
  let field: ((path: string) => void) | undefined;
  const done = (path: string): void => {
    if (field !== undefined) field(path);
    else {
      const kept = readDraft(store, session);
      writeDraft(store, session, { ...kept, text: withPath(kept.text, path) });
    }
  };
  const [all, setAll] = createSignal<readonly Upload[]>([]);
  const running = new Map<number, AbortController>();
  let last = 0;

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
      else {
        const why = problemOf(error);
        patch(id, { why });
        // Who closed the task has no use for it.
        if (field === undefined && deck.session(session) !== undefined) {
          fail(relayError({ ...why, message: `${file.name}: ${why.message}` }));
        }
      }
    } finally {
      running.delete(id);
    }
  };

  const uploads: Uploads = {
    all,
    busy: () => all().some((each) => each.why === undefined),
    add: (files) => {
      for (const file of files) void send(file);
    },
    drop: (id) => {
      running.get(id)?.abort();
      remove(id);
    },
    into: (next) => {
      field = next;
      return () => {
        if (field === next) field = undefined;
      };
    },
  };
  tasks.set(session, uploads);
  return uploads;
};
