// GitHub as this hub uses it: it says who somebody is, by number, and that is all that is asked.
// No mail address is read, so a private one, an unverified one or none at all signs in alike.
import {
  type IdentityProvider,
  type OAuthClientCredentials,
  type OAuthFetch,
  oidcIdentityProvider,
  type VerifiedIdentity,
} from '@ultimat3/auth';
import { isJsonObject } from '@ultimat3/core';
import { LOGIN_MAX, NAME_MAX, URL_MAX } from '@web/db';
import { GithubProfileError } from './errors';
import { PROVIDER } from './settings';

const AUTHORIZE_URL = 'https://github.com/login/oauth/authorize';
const EMAILS_URL = 'https://api.github.com/user/emails';

export interface GithubPerson {
  /** GitHub's numeric id, as text. */
  readonly id: string;
  readonly login: string;
  readonly name: string;
  readonly avatar: string | null;
}

export interface GithubOptions {
  /** Read when a person signs in, never at import. */
  readonly credentials: () => OAuthClientCredentials;
  readonly fetch: OAuthFetch;
  /** Development only: the page that stands in for GitHub's. */
  readonly authorizeUrl?: string | undefined;
}

/**
 * The framework's accounts are keyed by a mail address and joined by it. Two GitHub accounts can
 * hold one address, one after the other, and must stay two people: so the address is the id.
 * `.invalid` can never receive mail (RFC 2606).
 */
export const addressOf = (githubId: string): string => `gh-${githubId}@github.invalid`;

/** The framework asks GitHub for the mail addresses at every sign-in; answered here, with none. */
const withoutEmails =
  (send: OAuthFetch): OAuthFetch =>
  async (url, init) =>
    String(url) === EMAILS_URL ? Response.json([]) : await send(url, init);

export function githubProvider(options: GithubOptions): IdentityProvider {
  const inner = (): IdentityProvider =>
    oidcIdentityProvider({
      provider: PROVIDER,
      credentials: options.credentials(),
      fetch: withoutEmails(options.fetch),
    });
  return {
    id: PROVIDER,
    protocol: 'oidc',
    callbackMethod: 'GET',
    async begin(input) {
      const redirect = await inner().begin(input);
      if (options.authorizeUrl === undefined) return redirect;
      return {
        ...redirect,
        location: redirect.location.replace(AUTHORIZE_URL, options.authorizeUrl),
      };
    },
    answers: (state, params) => inner().answers(state, params),
    async complete(input) {
      const identity = await inner().complete(input);
      const { providerAccountId } = identity.profile;
      return {
        ...identity,
        profile: { ...identity.profile, email: addressOf(providerAccountId), emailVerified: true },
      };
    },
  };
}

const textOf = (value: unknown, max: number): string | null =>
  typeof value === 'string' && value.trim() !== '' ? value.trim().slice(0, max) : null;

const httpsOf = (value: unknown): string | null => {
  const text = textOf(value, URL_MAX);
  return text !== null && URL.canParse(text) && new URL(text).protocol === 'https:' ? text : null;
};

/** Who signed in, from what GitHub answered at this very sign-in. */
export async function personOf(identity: VerifiedIdentity): Promise<GithubPerson> {
  const id = identity.profile.providerAccountId;
  const body: unknown = await identity.oauth?.userinfo();
  const login = isJsonObject(body) ? textOf(body.login, LOGIN_MAX) : null;
  if (!isJsonObject(body) || login === null || !/^[1-9][0-9]{0,19}$/.test(id)) {
    throw new GithubProfileError();
  }
  return {
    id,
    login,
    name: textOf(body.name, NAME_MAX) ?? login,
    avatar: httpsOf(body.avatar_url),
  };
}
