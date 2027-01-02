// What a member is told when something with their files does not work, and what counts as a path.
import { MAX_FILE_BYTES, MAX_LOOK_BYTES } from '@web/protocol';
import { refuse } from '../problem';
import { MAX_PATH } from './read';
import type { Line, Ran, RunOptions } from './ssh/line';

const TERMINAL = 'Do that in a terminal there.';

/** The word a script says when it will not do a thing, and why. */
const WILL_NOT: Readonly<Record<string, readonly [message: string, fix?: string]>> = {
  home: ['That is the home folder, or what it is in.'],
  workspace: ['All repositories of the server are kept in it.', TERMINAL],
  repo: ['That is a whole repository, with all of its history.', TERMINAL],
  holds: ['There is a whole repository in it.', TERMINAL],
  git: ['That is what git keeps for itself. Without it the repository is broken.', TERMINAL],
  mount: ['Another disk is mounted there, or in it.', TERMINAL],
  itself: ['A folder cannot be moved into itself.'],
  disk: ['That is on another disk of the server.', TERMINAL],
  names: ['It has a second name on the server, which would be left with the old one.', TERMINAL],
  owner: ['It belongs to somebody else there, and would not any more.', TERMINAL],
};

/** The word for what is not as the person has seen it, so that nothing was done. */
const NOT_SEEN: Readonly<Record<string, readonly [message: string, fix?: string]>> = {
  seen: ['It is not what you saw any more, so it was left as it is.', 'Look at it again.'],
  staged: [
    'git holds a text of it that is in no commit yet, so it was left as it is.',
    'To have that one back, in a terminal there: git restore <file>',
  ],
  branch: ['Another branch is checked out there by now.'],
  kind: ['What has this name is something else now, so it was left as it is.', 'Look at it again.'],
};

export const failed = ({ code, out, err }: Ran): ReturnType<typeof refuse> => {
  switch (code) {
    case 3:
      return refuse('not_found', 'It is not there any more.');
    case 4:
      return refuse('not_allowed', 'You may not do this there with the user you sign in as.');
    case 6:
      return refuse('too_big', `This shows files of up to ${MAX_FILE_BYTES / 1024} KB.`);
    case 11:
      return refuse(
        'changed',
        'The file has changed on the server meanwhile, so nothing was saved.',
        'Copy your text, open the file again and put it in there.',
      );
    case 12:
      return refuse('exists', 'Something of that name is there already.', 'Take another name.');
    case 13: {
      const [message = 'This is not done from here.', fix] = WILL_NOT[out] ?? [];
      return refuse('not_allowed', message, fix);
    }
    case 14:
      return refuse('exists', 'One of the folders on the way there is a file.');
    case 15:
      return refuse(
        'not_allowed',
        'Some of it is still there: you may not delete that with the user you sign in as.',
      );
    case 17: {
      const [message = 'It has changed on the server meanwhile.', fix] = NOT_SEEN[out] ?? [];
      return refuse('changed', message, fix);
    }
    case 18:
      return refuse('too_big', `This shows text of up to ${MAX_LOOK_BYTES / 1024 ** 3} GB.`);
    default:
      break;
  }
  if (/no space left|quota exceeded/i.test(err)) {
    return refuse('disk_full', 'The disk of the server is full.');
  }
  if (/permission denied|not permitted|read-only file system/i.test(err))
    return failed({ code: 4, out, err });
  if (/name too long/i.test(err)) return refuse('invalid', 'That name is too long.');
  if (/index\.lock/.test(err)) {
    return refuse('busy', 'Another git is at work there.', 'Try again in a moment.');
  }
  return refuse('box_failed', err || 'The files could not be read there.');
};

export const noText = (): ReturnType<typeof refuse> =>
  refuse('not_text', 'This is no text, so it cannot be shown or saved here.');

/** These bytes as text; throws for what is none. */
export const textOf = (bytes: Uint8Array): string => {
  try {
    const text = new TextDecoder('utf-8', { fatal: true, ignoreBOM: true }).decode(bytes);
    if (!text.includes('\0')) return text;
  } catch {
    // Bytes that are no text: said below, as for one with a NUL.
  }
  throw noText();
};

/** The same of what a script has in base64. */
export const textIn = (packed: string): string => textOf(Buffer.from(packed, 'base64'));

/** Nothing in it that ends an argument. */
export const named = (path: string): string => {
  if (path === '' || path.includes('\0') || path.length > MAX_PATH) {
    throw refuse('invalid', 'This is no path on a server.');
  }
  return path;
};
/** Absolute, too. */
export const checked = (path: string): string => named(path.startsWith('/') ? path : '');
/**
 * For what is changed there: one place, whoever reads it. Above a link is not above it by its letters,
 * so a path with `..` in it can name two things.
 */
export const exact = (path: string): string => {
  if (/\/\.\.?(\/|$)/.test(checked(path))) {
    throw refuse('invalid', 'A path with `.` or `..` in it is not taken here.');
  }
  return path;
};

export type Runs = Pick<Line, 'run'>;

/** Runs `script`, and throws what a member is told when it did not work. */
export const runner =
  (line: Runs, script: string, usual: RunOptions = {}) =>
  async (args: readonly string[], more: RunOptions = {}): Promise<string> => {
    const ran = await line.run(script, { ...usual, ...more, args });
    if (ran.code !== 0) throw failed(ran);
    return ran.out;
  };
