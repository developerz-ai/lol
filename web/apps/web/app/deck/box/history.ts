// A short history as a line in a box of 100 by 100, and the sample under a pointer.
import type { Sample } from '@web/protocol';

/** Less than this is no history yet: the line then grows from the right. */
const SHORTEST_MS = 60_000;

export interface Span {
  readonly from: number;
  readonly to: number;
}

export const spanOf = (samples: readonly Sample[]): Span | undefined => {
  const first = samples[0];
  const last = samples.at(-1);
  if (first === undefined || last === undefined || first === last) return undefined;
  return { from: Math.min(first.at, last.at - SHORTEST_MS), to: last.at };
};

const SIZE = 100;
const short = (value: number): string => String(Math.round(value * 100) / 100);

/** `most`: the value at the top. */
export const linePath = (
  samples: readonly Sample[],
  pick: (sample: Sample) => number,
  most: number,
): string => {
  const span = spanOf(samples);
  if (span === undefined) return '';
  const wide = span.to - span.from;
  return samples
    .map((sample, at) => {
      const x = ((sample.at - span.from) / wide) * SIZE;
      const y = SIZE - (Math.min(most, Math.max(0, pick(sample))) / most) * SIZE;
      return `${at === 0 ? 'M' : 'L'}${short(x)} ${short(y)}`;
    })
    .join('');
};

/** The highest there was, rounded up to where a scale may end; at least `least`. */
export const topOf = (
  samples: readonly Sample[],
  pick: (sample: Sample) => number,
  least: number,
): number => Math.max(least, ...samples.map(pick)) * 1.1;

/** The sample nearest to `part` (0 to 1) of the width. */
export const sampleAt = (samples: readonly Sample[], part: number): Sample | undefined => {
  const span = spanOf(samples);
  if (span === undefined) return undefined;
  const at = span.from + (span.to - span.from) * part;
  let best: Sample | undefined;
  for (const sample of samples) {
    if (best === undefined || Math.abs(sample.at - at) < Math.abs(best.at - at)) best = sample;
  }
  return best;
};

/** Where a sample stands: 0 to 1 of the width. */
export const partAt = (samples: readonly Sample[], sample: Sample): number => {
  const span = spanOf(samples);
  return span === undefined ? 1 : (sample.at - span.from) / (span.to - span.from);
};
