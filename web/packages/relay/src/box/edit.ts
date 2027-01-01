// Files and folders made, moved and deleted from the page. Nothing here ever takes the place of
// something that is there, and nothing goes that is more than a person means.
import { refuse } from '../problem';
import { exact, type Runs, runner } from './refusal';
import script from './scripts/edit.sh' with { type: 'text' };

export interface Edit {
  make(path: string, kind: 'file' | 'dir'): Promise<void>;
  move(from: string, to: string): Promise<void>;
  /**
   * Refused with `changed` when it is no longer of that kind, a link being what it leads to, or was
   * last written at another time than `seen`, the `at` that git's list had.
   */
  delete(path: string, kind: 'file' | 'dir', seen?: number): Promise<void>;
}

/** A folder can have a hundred thousand files. */
const DELETE_MS = 5 * 60_000;

/** Without a slash at its end: of a link that would be what it leads to. Two are as one. */
const plain = (path: string): string =>
  exact(path)
    .replace(/\/+/g, '/')
    .replace(/(?<=.)\/$/, '');

/** A name for something that is not there yet. */
const fresh = (path: string): string => {
  if (path.endsWith('/')) throw refuse('invalid', 'This is no name for a file.');
  return plain(path);
};

export const editOf = (line: Runs): Edit => {
  const run = runner(line, script);
  return {
    make: async (path, kind) => {
      await run(['make', kind, fresh(path)]);
    },
    move: async (from, to) => {
      await run(['move', plain(from), fresh(to)]);
    },
    delete: async (path, kind, seen) => {
      await run(['delete', kind, plain(path), String(seen ?? '')], { timeoutMs: DELETE_MS });
    },
  };
};
