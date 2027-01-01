// Files and folders made, moved and deleted from the page, and files that are brought there. Nothing
// takes the place of something that is there, but for a file of which somebody has said so, and nothing
// goes that is more than a person means.
import { MAX_UPLOAD_BYTES } from '@web/protocol';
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
  /**
   * A file from elsewhere, and the folders on the way: refused with `exists` when something has that
   * name. With `seen`, the stamp that `files.bytes` gave for the file there, it takes the place of that
   * one, and is refused with `changed` once it is another. Answers where it was written. `size` is
   * known before: the parts go on as they come, and a file that was cut off is none.
   */
  put(
    path: string,
    body: ReadableStream<Uint8Array>,
    size: number,
    seen?: string,
  ): Promise<{ readonly path: string }>;
}

/** A folder can have a hundred thousand files. */
const DELETE_MS = 5 * 60_000;
/** A phone sends slowly; one that stops altogether is let go by the relay before. */
const PUT_MS = 60 * 60_000;

/** As `bytes.sh` writes it. */
const STAMP = /^\d+-\d+-[\d.-]+$/;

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

/** `long`: for what takes as long as a phone needs to send it, and is not to hold up what is read. */
export const editOf = (line: Runs, long: Runs = line): Edit => {
  const run = runner(line, script);
  const receive = runner(long, script);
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
    put: async (path, body, size, seen) => {
      if (size > MAX_UPLOAD_BYTES) {
        throw refuse('too_big', `A file can have ${MAX_UPLOAD_BYTES / 1024 / 1024} MB at most.`);
      }
      if (seen !== undefined && !STAMP.test(seen)) {
        throw refuse('invalid', 'This does not say which file it is to take the place of.');
      }
      const args = ['put', fresh(path), String(size), seen ?? ''];
      return { path: await receive(args, { input: body, timeoutMs: PUT_MS }) };
    },
  };
};
