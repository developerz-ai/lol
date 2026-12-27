// A link of the sidebar, pressed while the sidebar lies over the page.
import { useNav } from './nav';
import { placeOf } from './place';

/** Its place takes the sheet's step in the history: back does not open the sheet again. */
export const useFollow = (): ((event: MouseEvent) => void) => {
  const nav = useNav();
  return (event) => {
    // Without a sheet, or into another tab, it is the browser's.
    if (nav.sheet() === undefined || event.ctrlKey || event.metaKey || event.shiftKey) return;
    event.preventDefault();
    nav.go(placeOf((event.currentTarget as HTMLElement).getAttribute('href') ?? ''));
  };
};
