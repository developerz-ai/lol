// What the keys do to the chosen cell, as in every grid: https://www.w3.org/WAI/ARIA/apg/patterns/grid/

export interface Place {
  readonly row: number;
  readonly column: number;
}

export interface InSight {
  /** The first cell of which all is in sight. */
  readonly corner: Place;
  /** How many rows are. */
  readonly page: number;
}

const ARROWS: Readonly<Record<string, readonly [rows: number, columns: number]>> = {
  ArrowUp: [-1, 0],
  ArrowDown: [1, 0],
  ArrowLeft: [0, -1],
  ArrowRight: [0, 1],
};

type Pressed = Pick<KeyboardEvent, 'key' | 'code' | 'ctrlKey' | 'metaKey' | 'altKey' | 'shiftKey'>;

/** Ctrl+C, or Cmd+C; by the place of the key where the letters are not Latin. */
export const isCopy = ({ key, code, ctrlKey, metaKey, altKey, shiftKey }: Pressed): boolean =>
  (ctrlKey || metaKey) &&
  !altKey &&
  !shiftKey &&
  (key.toLowerCase() === 'c' || (key > '\u007f' && code === 'KeyC'));

/** Where a key leads to, also beyond the edges; the first one only chooses. */
export const stepOf = (
  { key, ctrlKey, metaKey, altKey }: Pressed,
  chosen: Place | undefined,
  { corner, page }: InSight,
): Place | undefined => {
  if (metaKey || altKey) return undefined;
  const { row, column } = chosen ?? corner;
  if (ctrlKey) {
    if (key === 'Home') return { row: 0, column: 0 };
    return key === 'End' ? { row: Infinity, column: Infinity } : undefined;
  }
  const arrow = ARROWS[key];
  if (arrow !== undefined) {
    return chosen === undefined ? corner : { row: row + arrow[0], column: column + arrow[1] };
  }
  switch (key) {
    case 'Home':
      return { row, column: 0 };
    case 'End':
      return { row, column: Infinity };
    case 'PageUp':
      return { row: row - page, column };
    case 'PageDown':
      return { row: row + page, column };
    default:
      return undefined;
  }
};
