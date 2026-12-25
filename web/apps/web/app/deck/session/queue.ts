// Where a task stands that waits for a place on its server.
import type { Session } from '@web/protocol';
import { takesPlace } from '../parts/state';

export interface Place {
  /** Those that hold the places, the longest there first. */
  readonly working: readonly Session[];
  /** How many go before it. */
  readonly before: number;
}

/** `all`: every session of its server. */
export const placeOf = (session: Session, all: readonly Session[]): Place => {
  const older = (a: Session, b: Session): number => a.startedAt - b.startedAt;
  const queue = all.filter((each) => each.state === 'queued').toSorted(older);
  const at = queue.findIndex((each) => each.id === session.id);
  return { working: all.filter(takesPlace).toSorted(older), before: Math.max(0, at) };
};
