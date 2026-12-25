// The two cookies of somebody who is signed in: the session, which only the hub reads, and who it
// is, which the page reads (`shared/who-is-here.ts`).
import { sessionCookie } from '@ultimat3/auth';
import { serializeSetCookie } from '@ultimat3/core';
import { hasRequest, setCookie, useRequestCookie } from '@ultimat3/http';
import { WHO_COOKIE } from '../../shared/who-is-here';
import { appAuth } from './auth';
import { COOKIE_MAX_AGE_S, IDLE_MS } from './settings';

/** It ends when the session does, so that it never names somebody who is out. */
export const whoCookie = (uid: string): string =>
  serializeSetCookie(WHO_COOKIE, uid, { httpOnly: false, maxAge: IDLE_MS / 1000 });

export const nobodyCookie = (): string =>
  serializeSetCookie(WHO_COOKIE, '', { httpOnly: false, maxAge: 0 });

/**
 * Hands both back with their time full again. Browsers drop a cookie after 400 days whatever it
 * says, so somebody who comes every day would still be signed out once a year.
 */
export function renewCookies(uid: string): void {
  // An action also runs without a request: a test, another action.
  if (!hasRequest()) return;
  const { policy } = appAuth().sessions;
  const token = useRequestCookie(policy.cookieName);
  if (token === null || token === '') return;
  setCookie(sessionCookie(token, policy, { maxAgeSeconds: COOKIE_MAX_AGE_S }));
  setCookie(whoCookie(uid));
}
