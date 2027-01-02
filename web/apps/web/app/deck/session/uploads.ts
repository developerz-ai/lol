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

interface Sending extends Upload {
  readonly stop: AbortController;
}

interface Task {
  readonly uploads: Uploads;
  readonly isNeeded: () => boolean;
}

const tasks = new Map<DeckId, Task>();

/** Each page of a task makes one. With nothing on its way and nothing to be read it goes again. */
const sweep = (): void => {
  for (const [id, { isNeeded }] of tasks) if (!isNeeded()) tasks.delete(id);
};

/** Those of one task, whoever has its page open. `fail` tells it where that is not in view. */
export const uploadsOf = (
  deck: Pick<Deck, 'upload' | 'session'>,
  session: DeckId,
  fail: (error: unknown) => void,
): Uploads => {
  const known = tasks.get(session);
  if (known !== undefined) return known.uploads;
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
  let last = 0;
  // Beside the signal, which is written later.
  let list: readonly Sending[] = [];
  const write = (next: readonly Sending[]): void => {
    list = next;
    setAll(next);
  };

  const patch = (id: number, next: Partial<Upload>): void =>
    write(list.map((each) => (each.id === id ? { ...each, ...next } : each)));
  const remove = (id: number): void => write(list.filter((each) => each.id !== id));

  const send = async (file: File): Promise<void> => {
    last += 1;
    const id = last;
    const stop = new AbortController();
    write([...list, { id, name: file.name, size: file.size, sent: 0, stop }]);
    try {
      const path = await deck.upload(session, file, {
        signal: stop.signal,
        onProgress: (sent) => patch(id, { sent }),
      });
      if (!stop.signal.aborted) done(path);
      remove(id);
    } catch (error) {
      // Given up, it is off the list.
      if (!stop.signal.aborted) {
        const why = problemOf(error);
        patch(id, { why });
        // Who closed the task has no use for it.
        if (field === undefined && deck.session(session) !== undefined) {
          fail(relayError({ ...why, message: `${file.name}: ${why.message}` }));
        }
      }
    }
    sweep();
  };

  const uploads: Uploads = {
    all,
    busy: () => all().some((each) => each.why === undefined),
    add: (files) => {
      for (const file of files) void send(file);
    },
    drop: (id) => {
      list.find((each) => each.id === id)?.stop.abort();
      remove(id);
    },
    into: (next) => {
      field = next;
      return () => {
        if (field === next) field = undefined;
        sweep();
      };
    },
  };
  tasks.set(session, {
    uploads,
    isNeeded: () =>
      field !== undefined ||
      list.some(({ why }) => why === undefined || deck.session(session) !== undefined),
  });
  return uploads;
};
