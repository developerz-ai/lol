// Every link from one place of the deck to another. Left to the browser, it would make a step of its
// own in the history, above that of a sheet that is open or was closed a moment ago, and Back would
// open that again.
import { useNav } from './nav';
import { placeOf } from './place';

/**
 * For what holds them all. A link has no `onClick` that leads elsewhere: Solid hears clicks at the
 * document, after this.
 */
export const useFollow = (): ((event: MouseEvent) => void) => {
  const nav = useNav();
  return (event) => {
    const href = (event.target as Element).closest('a')?.getAttribute('href');
    // Into another tab or window it is the browser's.
    if (!href?.startsWith('#/') || event.ctrlKey || event.metaKey || event.shiftKey) return;
    event.preventDefault();
    nav.go(placeOf(href));
  };
};
