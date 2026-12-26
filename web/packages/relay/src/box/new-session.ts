// What a session is made of before the box has it: its name, its folder, what is written of it.
import { refuse } from '../problem';
import type { StartSession } from './port';
import type { Meta } from './probe';
import { MAX_PATH } from './read';
import { otherName } from './view';

const GOAL_CHARS = 2000;

/** The folder as the box knows it. */
export const absolute = (dir: string, home: string): string => {
  const path = dir === '~' || dir.startsWith('~/') ? home + dir.slice(1) : dir;
  if (!path.startsWith('/')) throw refuse('invalid', 'The folder needs its whole path.');
  return path.length > 1 ? path.replace(/\/+$/, '') : path;
};

/** The folder it began in, the second line of what session.sh answers; `null` when that is none. */
export const folderIn = (out: string): string | null => {
  const dir = out.slice(out.indexOf('\n') + 1);
  return dir.startsWith('/') && dir.length <= MAX_PATH ? dir : null;
};

/** Off the list by now: only its folder is known, and that is told as well. */
const NOBODY = '-';

/** A session as session.sh wants it named, to begin where that one is. */
export const nameLike = (like: string | undefined, isKnown: (id: string) => boolean): string => {
  if (like === undefined) return '';
  const local = like.slice(like.indexOf('.') + 1);
  const name = otherName(local);
  if (name !== null) return `x-${name}`;
  return isKnown(local) ? local : NOBODY;
};

let count = 0;

/** Rises with time, so the queue is in order: the box sorts by name. */
export const newId = (): string => {
  count = (count + 1) % 1296;
  const random = crypto.getRandomValues(new Uint32Array(1))[0] ?? 0;
  const tail = (random % 1_679_616).toString(36).padStart(4, '0');
  return `${Date.now().toString(36)}${count.toString(36).padStart(2, '0')}${tail}`;
};

export const newMeta = (
  { kind, dir, line }: Pick<StartSession, 'kind' | 'dir' | 'line'>,
  { beside, model }: Pick<Meta, 'beside' | 'model'>,
): Meta => ({
  v: 1,
  kind,
  dir,
  beside,
  goal: line?.slice(0, GOAL_CHARS) ?? null,
  model: kind === 'lol' ? model : null,
  created: Date.now(),
});
