// The rows of one person's relays. Every statement is held to the actor's own by the framework
// (`personId` is the tenant column), so none of them says so again.
import { db, type Relay } from '@web/db';

export type { Relay };

/** More than anybody has: the list is read whole. */
export const RELAYS_MAX = 20;

export const relaysOf = (personId: string): Promise<readonly Relay[]> =>
  db.relays.where({ personId }).orderBy('position').limit(RELAYS_MAX).all();

export const relayById = (personId: string, id: string): Promise<Relay | null> =>
  db.relays.where({ personId, id }).one();

export const relayAt = (personId: string, address: string): Promise<Relay | null> =>
  db.relays.where({ personId, address }).one();

/** One after the other for each person: what was counted is still so when it is written. */
export const inTurn = <T>(work: () => Promise<T>): Promise<T> => db.relays.lockKey('list', work);

/** Two tabs that add the same address at once end with one row. */
export async function insertRelay(row: Omit<Relay, 'id' | 'addedAt'>): Promise<void> {
  await db.relays.upsertAll([row], { onConflict: ['personId', 'address'], onMatch: 'nothing' });
}

export async function renameRelay(id: string, name: string): Promise<Relay | null> {
  const [row] = await db.relays.updateWhereReturning({ id }, { name });
  return row ?? null;
}

export const deleteRelay = (personId: string, id: string): Promise<number> =>
  db.relays.where({ personId, id }).deleteAll();

/** In one statement. One removed at this very moment is `X_NOT_FOUND`, and nothing has moved. */
export async function placeRelays(ids: readonly string[]): Promise<void> {
  if (ids.length === 0) return;
  await db.relays.updateMany(ids.map((id, position) => ({ id, patch: { position } })));
}
