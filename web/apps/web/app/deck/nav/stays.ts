// An answer can come late. Who went on meanwhile, to another place or into a sheet, is not called
// back by it.
import { untrack } from 'solid-js';
import type { Nav } from './nav';
import { linkOf } from './place';

/** The sheet that is open, or else the page. */
const inView = (nav: Pick<Nav, 'place' | 'sheet'>) =>
  untrack(() => nav.sheet() ?? linkOf(nav.place()));

/**
 * Taken when something is asked; answers, when it is there, whether somebody still has the same in
 * view. `view`: where a sheet was closed just now, which the signal says only later.
 */
export const stays = (
  nav: Pick<Nav, 'place' | 'sheet'>,
  view: ReturnType<typeof inView> = inView(nav),
): (() => boolean) => {
  return () => inView(nav) === view;
};
