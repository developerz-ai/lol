// The keyboard of a phone lies over the page and the page is not told: its lower part, the line
// one types in, is under it. `visualViewport` knows what is left to see.

export interface Seen {
  readonly offsetTop: number;
  readonly height: number;
}

/** How much of an element that ends at `bottom` is out of sight. */
export const covered = (bottom: number, seen: Seen): number =>
  Math.max(0, Math.round(bottom - (seen.offsetTop + seen.height)));

/** Tells how much of `el` is covered, now and at each change. */
export const onCovered = (
  el: HTMLElement,
  view: VisualViewport | null,
  fn: (pixels: number) => void,
): (() => void) => {
  if (view === null) return () => {};
  let last = 0;
  const look = (): void => {
    // Zoomed in by hand there is less to see, but nothing lies over it.
    const now = view.scale > 1.01 ? 0 : covered(el.getBoundingClientRect().bottom, view);
    if (now === last) return;
    last = now;
    fn(now);
  };
  look();
  view.addEventListener('resize', look);
  view.addEventListener('scroll', look);
  return () => {
    view.removeEventListener('resize', look);
    view.removeEventListener('scroll', look);
  };
};
