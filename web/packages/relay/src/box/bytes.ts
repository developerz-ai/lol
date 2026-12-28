// A part of a file of a box as it is: what the page shows that is no text, a picture or a film. It
// comes in small parts, asked for one by one, so a file nobody looks at any more costs nothing and a
// terminal on the same connection waits for one part at most.
import { type FilePart, MAX_LOOK_BYTES, MAX_PART_BYTES } from '@web/protocol';
import { refuse } from '../problem';
import { MAX_PATH } from './read';
import script from './scripts/bytes.sh' with { type: 'text' };
import type { Line } from './ssh/line';

export interface PartOf {
  readonly at: number;
  readonly length: number;
  /** Of the first part: the others are of the same file, or refused with `changed`. */
  readonly stamp?: string | undefined;
}

export type ReadBytes = (path: string, part: PartOf) => Promise<FilePart>;

/** Beside the bytes: the first line of the answer, with a path of `MAX_PATH` in base64. */
const HEAD = 8 * 1024;

const failed = (code: number, err: string): ReturnType<typeof refuse> => {
  switch (code) {
    case 3:
      return refuse('not_found', 'It is not there any more.');
    case 4:
      return refuse('not_allowed', 'You may not do this there with the user you sign in as.');
    case 11:
      return refuse('changed', 'The file has changed on the server while it was read.');
    default:
      return refuse('box_failed', err || 'The files could not be read there.');
  }
};

export const bytesOf =
  (line: Pick<Line, 'run'>): ReadBytes =>
  async (path, { at, length, stamp = '' }) => {
    if (!path.startsWith('/') || path.includes('\0') || path.length > MAX_PATH) {
      throw refuse('invalid', 'This is no path on a server.');
    }
    if (length > MAX_PART_BYTES || at + length > MAX_LOOK_BYTES) {
      throw refuse('too_big', `This shows files of up to ${MAX_LOOK_BYTES / 1024 ** 3} GB.`);
    }
    const { code, out, err } = await line.run(script, {
      args: [path, String(at), String(length), stamp],
      max: Math.ceil(length / 3) * 4 + HEAD,
    });
    if (code !== 0) throw failed(code, err);
    const end = out.indexOf('\n');
    const [, size = '', now = '', real] = /^(\d+) (\S+)(?: (\S+))?$/.exec(out.slice(0, end)) ?? [];
    if (now === '') throw failed(1, '');
    return {
      ...{ size: Number(size), stamp: now, bytes: out.slice(end + 1) },
      ...(real !== undefined && { path: Buffer.from(real, 'base64').toString() }),
    };
  };

/** What may wait in the socket of a page when the next part is read for it. */
const LOW = 64 * 1024;
const LOOK_AGAIN_MS = 15;

/**
 * The next part, once the page has all but read the last one. Without this wait a slow phone has two
 * of them in its socket, which holds its terminals.
 */
export const whenRead = async <T>(
  /** Bytes in its socket that nobody has read, and whether it is gone. */
  page: { readonly waiting: number; readonly gone: boolean },
  read: () => Promise<T>,
): Promise<T> => {
  while (page.waiting > LOW) await Bun.sleep(LOOK_AGAIN_MS);
  if (page.gone) throw refuse('bad_token', 'The page is gone.');
  return read();
};
