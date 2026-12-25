// The rules of an account: what a sign-in grants, when a session is dead, how an account ends.
import {
  type Auth,
  type OAuthGrants,
  revokeSession,
  revokeUserSessions,
  type VerifiedIdentity,
} from '@ultimat3/auth';
import { mapBounded } from '@ultimat3/core';
import { MEMBER } from '../../shared/roles';
import { personOf } from './github';
import { deletePerson, deleteUser, idleSessions, savePerson } from './repo';
import { IDLE_MS } from './settings';

/** Everybody GitHub knows may come in. Their own rows are their own tenant. */
export async function grantsFor(identity: VerifiedIdentity): Promise<OAuthGrants> {
  const person = await personOf(identity);
  return { orgId: await savePerson(person), roles: [MEMBER], externalId: `gh:${person.id}` };
}

/** At most this many at one sign-in, so a long pause never makes one person wait. */
const SWEEP = 100;

/**
 * Ends the sessions nobody used for 90 days. One by one through the framework, never one DELETE:
 * that is how the push messages of the forgotten device end with it.
 */
export async function sweepSessions(auth: Auth): Promise<number> {
  const before = new Date(auth.clock.now().getTime() - IDLE_MS);
  const dead = await idleSessions(before, SWEEP);
  await mapBounded(dead, (id) => revokeSession(auth.sessions, id), { width: 4 });
  return dead.length;
}

export interface Account {
  /** The framework's user. */
  readonly userId: string;
  readonly personId: string;
}

/** Everything this hub knows of a person. Sessions first: with them go the push subscriptions. */
export async function deleteAccount(auth: Auth, { userId, personId }: Account): Promise<void> {
  await revokeUserSessions(auth, userId, 'the account was deleted');
  await deletePerson(personId);
  await deleteUser(userId);
}
