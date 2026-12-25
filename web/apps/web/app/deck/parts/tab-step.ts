// Walking a row of things with the keyboard.

/** The tab that an arrow, Home or End leads to from `at`; `undefined` for any other key. */
export const tabStep = (key: string, at: number, length: number): number | undefined => {
  if (length === 0) return undefined;
  if (key === 'ArrowRight') return (at + 1) % length;
  if (key === 'ArrowLeft') return (at - 1 + length) % length;
  if (key === 'Home') return 0;
  return key === 'End' ? length - 1 : undefined;
};
