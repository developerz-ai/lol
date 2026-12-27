// When a machine's meter stops being quiet.

/** Percent: from here on a machine's meter is worth a look. */
const HIGH = 80;
/** Above this it is red: a build of a large project may not fit any more. */
const FULL = 85;

export type Level = 'calm' | 'high' | 'bad';

export const levelOf = (value: number | null): Level => {
  if (value === null || value < HIGH) return 'calm';
  return value > FULL ? 'bad' : 'high';
};
