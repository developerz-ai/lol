// How large the letters of a terminal are.

export const FONT = {
  /** On a phone, held upright. */
  hand: 12,
  desk: 13,
  min: 7,
  max: 24,
} as const;

const COLUMNS = 80;

/**
 * 80 columns where letters that size can still be read. Else a readable size: about 60 columns on
 * a phone, and the shell and lol wrap at the width they are told.
 *
 * `advance`: the width of a letter as a share of its size.
 */
export const fontFor = (width: number, advance: number, hand: boolean): number => {
  if (!hand || width <= 0) return FONT.desk;
  const fits = Math.floor(width / (COLUMNS * advance));
  return fits >= FONT.hand ? Math.min(fits, FONT.desk) : FONT.hand;
};

export const pinched = (size: number, scale: number): number =>
  Math.min(FONT.max, Math.max(FONT.min, Math.round(size * scale)));
