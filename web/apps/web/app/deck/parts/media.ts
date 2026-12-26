// What the window is like, as a signal.
import { createSignal, onSettled } from 'solid-js';

/** From `md` on there is a sidebar, and room for panes side by side: DESIGN.md. */
export const ROOMY = '(min-width: 48rem)';

export const createMedia = (query: string): (() => boolean) => {
  const media = matchMedia(query);
  const [fits, setFits] = createSignal(media.matches);
  onSettled(() => {
    const read = (): void => {
      setFits(media.matches);
    };
    media.addEventListener('change', read);
    return () => media.removeEventListener('change', read);
  });
  return fits;
};
