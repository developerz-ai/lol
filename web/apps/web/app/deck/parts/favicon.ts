// The mark as a picture outside the page.
import { INK, MOUTH_SMALL, TAB, tile } from '../../../shared/mark';

// Of the highlighter in shared/global.scss: no token reaches a tab.
const MARK = '#ffe14a';

/** For the browser's tab: with work for you its whole tile is yellow, and the mark is ink. */
export const favicon = (lit: boolean): string => {
  const svg = lit
    ? tile({ ground: MARK, colours: { bars: INK, face: INK, mouth: MARK }, mouth: MOUTH_SMALL })
    : tile(TAB);
  return `data:image/svg+xml,${encodeURIComponent(svg)}`;
};
