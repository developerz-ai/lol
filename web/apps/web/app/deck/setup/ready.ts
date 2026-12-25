// When a new server can take its first task.
import type { Box, StepId } from '@web/protocol';

/** lol works without them: less memory to spare, no pull requests. */
const EXTRA: ReadonlySet<StepId> = new Set(['memory', 'github']);

export const isReady = ({ state, setup }: Pick<Box, 'state' | 'setup'>): boolean =>
  state === 'online' &&
  setup.every((step) => step.state === 'done' || step.state === 'skipped' || EXTRA.has(step.id));
