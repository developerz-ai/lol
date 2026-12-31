// Files and folders made, moved and deleted from the page. Nothing here ever takes the place of
// something that is there, and nothing goes that is more than a person means.
import { posix } from 'node:path';
import { refuse } from '../problem';
import { checked, type Runs, runner } from './refusal';
import script from './scripts/edit.sh' with { type: 'text' };

export interface Edit {
  make(path: string, kind: 'file' | 'dir'): Promise<void>;
  move(from: string, to: string): Promise<void>;
  /** Refused with `changed` when it is no longer of that kind, a link being what it leads to. */
  delete(path: string, kind: 'file' | 'dir'): Promise<void>;
}

/** A folder can have a hundred thousand files. */
const DELETE_MS = 5 * 60_000;

/** As it is written, without `..` and a slash at its end: those would name another thing. */
const plain = (path: string): string => {
  const at = posix.normalize(checked(path));
  return at === '/' ? at : at.replace(/\/$/, '');
};

/** A name for something that is not there yet. */
const fresh = (path: string): string => {
  const at = plain(path);
  if (at === '/' || /\/\.{0,2}$/.test(path)) throw refuse('invalid', 'This is no name for a file.');
  return at;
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
    delete: async (path, kind) => {
      await run(['delete', kind, plain(path)], { timeoutMs: DELETE_MS });
    },
  };
};
