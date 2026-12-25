// The mark, l☺l, once: the pages, the deck, the browser's tab, the app icons and the site of the
// CLI all draw it from here (`dev/pictures.ts` writes the files).
//
// It stands on a grid of 14 by 11. In a tab of 16 px one step is one pixel, and in every multiple
// of it the edges stay sharp: a height of 22, 44 or 55 px is a good one, 20 is not.

/** The face is the same in both themes: this yellow holds its edge on white without a ring. */
export const SMILE = '#ffcc00';
export const INK = '#18181d';
export const PAPER = '#fafafc';

export const MARK_BOX = '0 0 14 11';
/** The two bars: x, and what they share. */
export const BARS = [0, 12] as const;
export const BAR = { width: 2, height: 11, rx: 1 } as const;
export const FACE = { cx: 7, cy: 7, r: 4 } as const;
export const MOUTH = 'M4.75 6h4.5a.45.45 0 0 1 .45.45a2.7 2.75 0 0 1-5.4 0a.45.45 0 0 1 .45-.45z';
/** For 32 px and less, where the edge of the mouth would be a grey pixel: wider, on the grid. */
export const MOUTH_SMALL = 'M4 6h6a3 3 0 0 1-6 0z';

/** Nothing to laugh about: offline, or a page that is not there. */
export const MOUTH_SHUT = 'M4.75 7h4.5a.45.45 0 0 1 0 .9h-4.5a.45.45 0 0 1 0-.9z';

export interface MarkColours {
  readonly bars: string;
  readonly face: string;
  readonly mouth: string;
}

/** On a dark ground, on a light one. */
export const ON_DARK: MarkColours = { bars: PAPER, face: SMILE, mouth: INK };
export const ON_LIGHT: MarkColours = { bars: INK, face: SMILE, mouth: INK };

/** The mark's own shapes, for a picture outside a page. */
export const markShapes = (colours: MarkColours, mouth: string = MOUTH): string => {
  const bars = BARS.map(
    (x) => `<rect x="${x}" width="${BAR.width}" height="${BAR.height}" rx="${BAR.rx}"/>`,
  ).join('');
  const face = `<circle cx="${FACE.cx}" cy="${FACE.cy}" r="${FACE.r}" fill="${colours.face}"/>`;
  return `<g fill="${colours.bars}">${bars}</g><g>${face}<path fill="${colours.mouth}" d="${mouth}"/></g>`;
};

export interface Tile {
  readonly ground: string;
  readonly colours: MarkColours;
  /** How much of the tile the mark takes: 1 leaves one step on each side. */
  readonly scale?: number;
  /** 0 for a system that cuts its own corners. */
  readonly corner?: number;
  readonly mouth?: string;
}

/** The mark on a tile of 16 by 16, as one SVG file. */
export const tile = (of: Tile): string => {
  const scale = of.scale ?? 1;
  const at = (middle: number): number => Number((8 - middle * scale).toFixed(3));
  // On the grid it stands half a step above the middle; every other size is free to be there.
  const place = scale === 1 ? 'translate(1 2)' : `translate(${at(7)} ${at(5.5)}) scale(${scale})`;
  return (
    `<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 16 16" role="img" aria-label="lol">` +
    `<title>lol</title><rect width="16" height="16" rx="${of.corner ?? 3.5}" fill="${of.ground}"/>` +
    `<g transform="${place}">${markShapes(of.colours, of.mouth)}</g></svg>`
  );
};

/** The picture of the tab, wherever nobody waits for anything. */
export const TAB: Tile = { ground: INK, colours: ON_DARK, mouth: MOUTH_SMALL };
