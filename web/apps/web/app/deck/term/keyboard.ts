// The keyboard of a phone lies over the page and the page is not told: its lower part, the line
// one types in, is under it. `visualViewport` knows what is left to see. Some phones make the page
// itself smaller, and say so after the other: then nothing is covered any more.

export interface Seen {
  readonly offsetTop: number;
  readonly height: number;
}

type Heard = Pick<EventTarget, 'addEventListener' | 'removeEventListener'>;

const onEach = (view: VisualViewport, page: Heard, look: () => void): (() => void) => {
  const all = [
    [view, 'resize'],
    [view, 'scroll'],
    [page, 'resize'],
  ] as const;
  look();
  for (const [from, type] of all) from.addEventListener(type, look);
  return () => {
    for (const [from, type] of all) from.removeEventListener(type, look);
  };
};

// Zoomed in by hand there is less to see, but nothing lies over it.
const isZoomed = (view: VisualViewport): boolean => view.scale > 1.01;

/** How much of an element that ends at `bottom` is out of sight. */
export const covered = (bottom: number, seen: Seen): number =>
  Math.max(0, Math.round(bottom - (seen.offsetTop + seen.height)));

/** Tells how much of `el` is covered, now and at each change. */
export const onCovered = (
  el: HTMLElement,
  view: VisualViewport | null,
  page: Heard,
  fn: (pixels: number) => void,
): (() => void) => {
  if (view === null) return () => {};
  let last = 0;
  return onEach(view, page, () => {
    const now = isZoomed(view) ? 0 : covered(el.getBoundingClientRect().bottom, view);
    if (now === last) return;
    last = now;
    fn(now);
  });
};

/** What a keyboard leaves of a page of that height, now and at each change; `null`: there is none. */
export const onKeyboard = (
  view: VisualViewport | null,
  page: Heard,
  heightOf: () => number,
  fn: (seen: Seen | null) => void,
): (() => void) => {
  if (view === null) return () => {};
  return onEach(view, page, () => {
    const { offsetTop, height } = view;
    const isOpen = !isZoomed(view) && covered(heightOf(), { offsetTop: 0, height }) > 0;
    fn(isOpen ? { offsetTop: Math.round(offsetTop), height: Math.round(height) } : null);
  });
};
