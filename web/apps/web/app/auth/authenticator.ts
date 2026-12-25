// Who a request is: the session its cookie names, or nobody. The one authenticator of this app.
import { type Auth, authenticate } from '@ultimat3/auth';
import { type Actor, isSessionRefusal } from '@ultimat3/core';
import { configureAuthenticator } from '@ultimat3/http';
import { appAuth } from './auth';

export interface SessionRequest {
  cookie(name: string): string | null;
}

/**
 * A cookie naming no live session is what a browser holds after 90 days away: a visitor, not an
 * error. A database that does not answer stays an error, as it says nothing about the visitor.
 */
export const sessionAuthenticator =
  (auth: () => Auth) =>
  async (request: SessionRequest): Promise<Actor | null> => {
    const current = auth();
    const token = request.cookie(current.sessions.policy.cookieName);
    if (token === null || token === '') return null;
    try {
      return await authenticate(current, token);
    } catch (error) {
      if (isSessionRefusal(error)) return null;
      throw error;
    }
  };

// Module scope is the wiring: the boot scan imports every module under apps/ before it listens.
configureAuthenticator(sessionAuthenticator(appAuth));
