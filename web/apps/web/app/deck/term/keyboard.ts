// The keyboard of a phone lies over the page and the page is not told: its lower part, the line
// one types in, is under it. `visualViewport` knows what is left to see. Some phones make the page
// itself smaller, and say so after the other: then nothing is covered any more.

export interface Seen {
  readonly offsetTop: number;
  readonly height: number;
}

type Heard = Pick<EventTarget, 'addEventListener' | 'removeEventListener'>;

// Zoomed in by hand there is less to see, but nothing lies over it.
const isZoomed = (view: VisualViewport): boolean => view.scale > 1.01;

/** What a keyboard leaves of a page of that height, now and at each change; `null`: there is none. */
export const onKeyboard = (
  view: VisualViewport | null,
  page: Heard,
  heightOf: () => number,
  fn: (seen: Seen | null) => void,
): (() => void) => {
  if (view === null) return () => {};
  const look = (): void => {
    const { offsetTop, height } = view;
    // The page's height is a whole number, at any zoom: a part of a pixel is no keyboard.
    const isOpen = !isZoomed(view) && heightOf() - height >= 1;
    fn(isOpen ? { offsetTop: Math.round(offsetTop), height: Math.round(height) } : null);
  };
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

/**
 * Every stylesheet goes by it in place of the window's height (`t.seen()`): also a sheet and a
 * notice, which are in no part of the page that could be made smaller for them.
 */
export const tellStyles = (root: Pick<CSSStyleDeclaration, 'setProperty'>, seen: Seen | null) => {
  root.setProperty('--seen', seen === null ? null : `${seen.height}px`);
  root.setProperty('--seen-from', seen === null ? null : `${seen.offsetTop}px`);
};

// The field of a terminal is not where its letters are, and the terminal is in sight as it is.
const TYPED_INTO = 'input, textarea:not(.xterm *), [contenteditable]';

/**
 * The browser brings a field over the keyboard once, before the page has made room for that: then
 * the page moves, and the field is where nobody sees it.
 */
export const keepInSight = (field: Element | null): void => {
  if (field?.matches(TYPED_INTO)) field.scrollIntoView({ block: 'nearest' });
};
