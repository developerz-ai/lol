// What a page needs to talk to one relay: a token for it alone, and one the relay can use to send
// its owner a push message through this hub.

import { type Claims, signJwt, verifyJwt } from '../keys/jwt';
import type { HubKeys } from '../keys/signing';

const HOUR_S = 60 * 60;
export const NOTIFY_S = 90 * 24 * HOUR_S;

/** What a relay checks: seat relay reads exactly these. */
export interface RelayClaims extends Claims {
  readonly login: string;
  readonly name: string;
  readonly avatar: string | null;
}

/** For this hub's own eyes. */
export interface NotifyClaims extends Claims {
  readonly relay: string;
  readonly user: string;
  readonly person: string;
}

export interface Holder {
  /** GitHub's numeric id. */
  readonly githubId: string;
  readonly login: string;
  readonly name: string;
  readonly avatar: string | null;
  readonly userId: string;
  readonly personId: string;
}

export interface Access {
  readonly token: string;
  /** Milliseconds since the epoch. */
  readonly expiresAt: number;
  readonly notify: string;
}

export const uidOf = (githubId: string): string => `gh:${githubId}`;

export interface AccessInput {
  readonly keys: HubKeys;
  readonly origin: string;
  readonly holder: Holder;
  readonly relay: { readonly id: string; readonly address: string };
  readonly now: Date;
}

export async function accessTo(input: AccessInput): Promise<Access> {
  const { keys, origin, holder, relay } = input;
  const iat = Math.floor(input.now.getTime() / 1000);
  const about = { iss: origin, sub: uidOf(holder.githubId), iat };
  const relayClaims: RelayClaims = {
    ...about,
    aud: relay.address,
    exp: iat + HOUR_S,
    login: holder.login,
    name: holder.name,
    avatar: holder.avatar,
  };
  const notifyClaims: NotifyClaims = {
    ...about,
    // Never a relay's: this one opens nothing there, and the other nothing here.
    aud: origin,
    exp: iat + NOTIFY_S,
    relay: relay.id,
    user: holder.userId,
    person: holder.personId,
  };
  const [token, notify] = await Promise.all([
    signJwt(keys, relayClaims),
    signJwt(keys, notifyClaims),
  ]);
  return { token, expiresAt: relayClaims.exp * 1000, notify };
}

/** Whose push a notify token is for, or `null` for a token that is not one of ours, or too old. */
export async function readNotify(
  keys: HubKeys,
  origin: string,
  token: string,
  now: Date,
): Promise<{ relay: string; user: string; person: string } | null> {
  const claims = await verifyJwt(keys, token, { iss: origin, aud: origin, nowMs: now.getTime() });
  if (claims === null) return null;
  const relay = claims.relay;
  const user = claims.user;
  const person = claims.person;
  return typeof relay === 'string' && typeof user === 'string' && typeof person === 'string'
    ? { relay, user, person }
    : null;
}
