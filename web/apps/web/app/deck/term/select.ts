// Selecting with a finger: where it starts, a word, and how far it goes.

/** `row` counts from the top of the scrollback. */
export interface Cell {
  readonly col: number;
  readonly row: number;
}

export interface Span extends Cell {
  /** In cells, over the ends of lines. */
  readonly length: number;
}

const BREAKS = /[\s"'`()[\]{}<>|,;]/;

/** The word at `col`: a path, a link, an option in one piece; between words, that one place. */
export const wordAt = (line: string, col: number, row: number): Span => {
  const at = line[col];
  if (at === undefined || BREAKS.test(at)) return { col, row, length: 1 };
  let from = col;
  let to = col;
  while (from > 0 && !BREAKS.test(line[from - 1] ?? ' ')) from -= 1;
  while (to + 1 < line.length && !BREAKS.test(line[to + 1] ?? ' ')) to += 1;
  return { col: from, row, length: to - from + 1 };
};

/** From the word it began with to the cell under the finger, whichever comes first. */
export const spanTo = (word: Span, to: Cell, cols: number): Span => {
  const start = word.row * cols + word.col;
  const end = start + word.length;
  const at = to.row * cols + to.col;
  const from = Math.min(start, at);
  const until = Math.max(end, at + 1);
  return { col: from % cols, row: Math.floor(from / cols), length: until - from };
};
