// The mark as a picture outside the page.
import { INK, MOUTH_SMALL, ON_DARK, PAPER, tile } from '../../../shared/mark';

// Of the highlighter in shared/global.scss: no token reaches a tab.
const MARK = '#ffe14a';

/** For the browser's tab: its face is white, and with work for you the whole tile is yellow. */
export const favicon = (lit: boolean): string => {
  const svg = lit
    ? tile({ ground: MARK, colours: { bars: INK, face: INK, mouth: MARK }, mouth: MOUTH_SMALL })
    : tile({ ground: INK, colours: { ...ON_DARK, face: PAPER }, mouth: MOUTH_SMALL });
  return `data:image/svg+xml,${encodeURIComponent(svg)}`;
};
