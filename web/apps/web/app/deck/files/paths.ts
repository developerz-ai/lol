// Paths on a server: there it is `/` between folders, whatever this browser runs on.
import { asShown } from '../parts/from-relay';

export const inFolder = (dir: string, name: string): string => `${dir === '/' ? '' : dir}/${name}`;

/** The folder it is in; of `/` itself. */
export const above = (path: string): string => path.slice(0, path.lastIndexOf('/')) || '/';

/** Without its folder. */
export const nameOf = (path: string): string => path.slice(path.lastIndexOf('/') + 1);

/** The same as it is drawn. */
export const shownName = (path: string): string => asShown(nameOf(path));

/** `/` is not under itself either: a way up ends there. */
export const isUnder = (dir: string, path: string): boolean =>
  path !== dir && path.startsWith(inFolder(dir, ''));

export const isIn = (dir: string, path: string): boolean => path === dir || isUnder(dir, path);

/** As it is called from `dir` on; one that is not in there keeps its whole path. */
export const from = (dir: string, path: string): string =>
  isUnder(dir, path) ? path.slice(inFolder(dir, '').length) : path;

/** The folders one opens on the way from `dir` down to what is at `path`, the nearest one first. */
export const between = (dir: string, path: string): readonly string[] => {
  const out: string[] = [];
  for (let each = above(path); isUnder(dir, each) && each !== '/'; each = above(each))
    out.push(each);
  return out;
};

/** What was at `path`, once `was` has become `now`: only what is in there has moved along. */
export const movedPath = (path: string, was: string, now: string): string =>
  isIn(was, path) ? now + path.slice(was.length) : path;
