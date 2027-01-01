// The name somebody types for a file or a folder: where it leads to, and why it cannot be one. A
// name with slashes makes the folders on the way, and `..` goes up, so that a new name also moves.
import type { FileList } from '@web/protocol';
import { asSeen } from '../../parts/from-relay';
import { above, inFolder, isUnder, nameOf } from '../paths';

/** What a file system takes for one name, in bytes. */
const LONGEST = 255;

/** `undefined`: it cannot be a name. */
export const targetOf = (dir: string, typed: string): string | undefined => {
  let path = dir;
  const parts = typed.trim().split('/');
  for (const part of parts) {
    if (part === '..') path = above(path);
    else if (part === '' || part === '.' || asSeen(part) !== part) return undefined;
    else if (new TextEncoder().encode(part).length > LONGEST) return undefined;
    else path = inFolder(path, part);
  }
  return parts.at(-1) === '..' ? undefined : path;
};

export type Fault = 'bad' | 'taken' | 'inside';

export interface Naming {
  readonly dir: string;
  readonly typed: string;
  /** What gets another name; it may keep its own. */
  readonly was?: string | undefined;
  /** What is known of a folder. */
  readonly list: (dir: string) => FileList | undefined;
}

/** What is wrong with it, as far as this page knows. Nothing typed is no fault: it is not done yet. */
export const faultOf = ({ dir, typed, was, list }: Naming): Fault | undefined => {
  if (typed.trim() === '') return undefined;
  const path = targetOf(dir, typed);
  if (path === undefined) return 'bad';
  if (path === was) return undefined;
  if (was !== undefined && isUnder(was, path)) return 'inside';
  const kindOf = (each: string) =>
    list(above(each))?.entries.find(({ name }) => name === nameOf(each))?.kind;
  if (kindOf(path) !== undefined) return 'taken';
  // A file on the way takes the place of the folder that would have to be there.
  for (let each = above(path); isUnder(dir, each); each = above(each)) {
    if (kindOf(each) === 'file') return 'taken';
  }
  return undefined;
};

/** So much of a name is marked to be typed over: not its ending. */
export const stemOf = (name: string, kind: 'dir' | 'file'): number => {
  const dot = name.lastIndexOf('.');
  return kind === 'file' && dot > 0 ? dot : name.length;
};
