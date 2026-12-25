// When a machine's meter stops being quiet.

/** From when on a machine's meter is worth a look, and from when it hurts: percent. */
const HIGH = 80;
const BAD = 90;

export type Level = 'calm' | 'high' | 'bad';

export const levelOf = (value: number | null): Level => {
  if (value === null || value < HIGH) return 'calm';
  return value < BAD ? 'high' : 'bad';
};
