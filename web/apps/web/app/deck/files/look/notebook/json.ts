// A value as JSON over many lines, when somebody can read it and a page can hold it. With each level
// of a deep one its lines grow, and all together by the square of the levels.

const DEEPEST = 40;
const MOST = 20_000;

/** `undefined`: there is none, or too much of it. */
export const jsonIn = (value: unknown): string | undefined => {
  if (value === undefined || typeof value === 'string') return value;
  let left = MOST;
  let level: readonly unknown[] = [value];
  for (let deep = 0; level.length > 0; deep += 1) {
    left -= level.length;
    if (left < 0 || deep > DEEPEST) return undefined;
    level = level.flatMap((each) =>
      typeof each === 'object' && each !== null ? Object.values(each) : [],
    );
  }
  return JSON.stringify(value, null, 2);
};
