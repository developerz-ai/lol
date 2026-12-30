// Every link from one place of the deck to another. Left to the browser, it would make a step of its
// own in the history, above that of a sheet that is open or was closed a moment ago, and Back would
// open that again.
import { useNav } from './nav';
import { type Place, placeOf } from './place';

const sectionOf = (place: Place): string | undefined =>
  place.at === 'settings' ? place.section : undefined;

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
    const [from, to] = [nav.place(), placeOf(href)];
    // Beside each other the sections of the settings are one page: back leaves them all.
    const isBeside = sectionOf(from) !== undefined && sectionOf(to) !== undefined;
    nav.go(to, { replace: isBeside });
  };
};
