// Who may sign in at a box: the member's key goes into its authorized_keys, and an old one out.
import type { Problem } from '@web/protocol';
import { problemIn, refuse } from '../problem';
import { sameKey } from './keys';
import type { KeyPair } from './port';
import keysScript from './scripts/keys.sh' with { type: 'text' };
import type { Line, Ran } from './ssh/line';

export const trust = async (line: Line, key: KeyPair): Promise<void> => {
  const ran = await line.run(keysScript, { args: ['trust', key.publicKey] });
  if (ran.code === 0) return;
  throw refuse(
    'box_failed',
    `Your key could not be added there: ${ran.err || 'authorized_keys cannot be written'}`,
  );
};

/** The same for whoever came with a password: what went wrong, if anything did. */
export const letIn = async (line: Line, key: KeyPair): Promise<Problem | null> => {
  try {
    await trust(line, key);
    return null;
  } catch (error) {
    return problemIn(error) ?? { code: 'box_failed', message: 'Your key was not added.' };
  }
};

/** Signs in anew with the member's key of now, and no other. */
export const prove = async (line: Line): Promise<void> => {
  const { code, err } = await line.runAnew('exit 0');
  if (code !== 0) throw refuse('box_failed', `Nothing runs there with your key: ${err || code}`);
};

/** Over a connection which the key that took its place has signed in, so it is known to work. */
const replaced = async (line: Line, publicKey: string, now: () => string): Promise<Ran> => {
  const args = (): readonly string[] => {
    const other = now();
    if (other !== '' && !sameKey(other, publicKey)) return ['distrust', publicKey, other];
    throw refuse('no_new_key', 'No other key has taken the place of this one, so it stays there.');
  };
  args(); // before a connection is made for it, and once more as it is sent: they may be back at it
  return line.runAnew(keysScript, args);
};

/** `now`: the member's key that has taken the place of this one, `null` when they leave. */
export const distrust = async (
  line: Line,
  publicKey: string,
  now: (() => string) | null,
): Promise<void> => {
  const ran =
    now === null
      ? await line.last(keysScript, ['distrust', publicKey, ''])
      : await replaced(line, publicKey, now);
  if (ran === null || ran.code === 0) return;
  if (ran.code === 7) {
    throw refuse('no_new_key', 'Your new key is not on this server, so the old one stays there.');
  }
  throw refuse('box_failed', `The old key could not be taken off: ${ran.err || 'try again'}`);
};

/** For a key that `trust` has put there. */
export const STILL_REFUSED: Problem = {
  code: 'refused_key',
  message: 'Your key was added there, but the server still refuses it.',
  fix: 'Look for PubkeyAuthentication and AuthorizedKeysFile in its sshd settings.',
};
