// The way to a folder in parts, each a folder of its own.
import { above, isIn, shownName } from '../paths';

interface Crumb {
  readonly name: string;
  readonly dir: string;
}

/** So many where no repository says where to begin. */
const FEW = 3;

/** From the repository down to this folder; outside of one the last few folders. */
export const crumbsOf = (dir: string, root: string | undefined): readonly Crumb[] => {
  const crumbs: Crumb[] = [];
  const isInside = root !== undefined && isIn(root, dir);
  for (let each = dir; ; each = above(each)) {
    crumbs.unshift({ name: shownName(each) || '/', dir: each });
    const isFirst = isInside ? each === root : crumbs.length === FEW;
    if (isFirst || each === '/') return crumbs;
  }
};
