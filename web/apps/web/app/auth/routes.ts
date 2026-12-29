// The plain HTTP side of signing in: two legs to GitHub and back, and the way out. Whatever goes
// wrong ends on the sign-in page with a reason, never on the framework's JSON. The way back needs no
// check for robots: its sealed state proves that this browser was let through at the start.
import {
  type Auth,
  type IdentityProvider,
  identityProviderRoutes,
  logout,
  type OAuthGrants,
  readSessionCookie,
  signOutHeaders,
} from '@ultimat3/auth';
import { isAnonymous, logger, renderThrowable } from '@ultimat3/core';
import type { RequestContext, Route, UltimateRequest } from '@ultimat3/http';
import type { Captcha, NoPerson } from './captcha';
import { nobodyCookie, whoCookie } from './cookie';
import { grantsFor, sweepSessions } from './service';
import {
  CALLBACK_PATH,
  DECK_PATH,
  PROVIDER,
  SIGN_IN_PATH,
  SIGN_OUT_PATH,
  START_PATH,
} from './settings';

export type Refusal = 'cancelled' | 'again' | 'github' | 'broken' | NoPerson;

const REFUSALS: Readonly<Record<string, Refusal>> = {
  X_OAUTH_DENIED: 'cancelled',
  X_OAUTH_STATE_INVALID: 'again',
  X_OAUTH_EXCHANGE_FAILED: 'github',
  X_LOL_GITHUB_PROFILE: 'github',
};

/** A person signs in a few times a day; a loop ends here. */
const BUCKET = { capacity: 20, refillPerSecond: 0.2 } as const;

const codeOf = async (response: Response): Promise<string> => {
  const body: unknown = await response.json().catch(() => null);
  const code = typeof body === 'object' && body !== null && 'code' in body ? body.code : null;
  return typeof code === 'string' ? code : '';
};

const refused = (
  why: Refusal,
  headers = new Headers({ 'cache-control': 'no-store' }),
): Response => {
  headers.set('location', `${SIGN_IN_PATH}?why=${why}`);
  return new Response(null, { status: 303, headers });
};

/** Both legs carry a one-time handshake, so no cache may keep them. */
async function toBrowser(response: Response): Promise<Response> {
  const headers = new Headers({ 'cache-control': 'no-store' });
  for (const cookie of response.headers.getSetCookie()) headers.append('set-cookie', cookie);
  const location = response.headers.get('location');
  if (response.status < 400 && location !== null) {
    headers.set('location', location);
    return new Response(null, { status: response.status, headers });
  }
  return refused(REFUSALS[await codeOf(response)] ?? 'broken', headers);
}

/**
 * The same way on for the page's script, which posted a token: a form's own redirect to GitHub is
 * stopped by the browser (`form-action`), and a token in an address would stay in logs.
 */
function toScript(way: Response): Response {
  const headers = new Headers(way.headers);
  headers.delete('location');
  return Response.json({ to: way.headers.get('location') }, { headers });
}

/**
 * The framework writes into a session which address and browser it began with. Nothing here reads
 * them, so the hub keeps neither beside a person: the framework is told neither.
 */
const unmarked = (request: Request): Request => {
  const headers = new Headers(request.headers);
  headers.delete('user-agent');
  return new Request(request, { headers });
};

export interface SignInDeps {
  readonly auth: () => Auth;
  readonly provider: () => IdentityProvider;
  readonly baseUrl: string;
  /** Seals the handshake between the two legs. */
  readonly secret: () => string | undefined;
  /** Without it nobody is asked whether they are a person. */
  readonly captcha?: Captcha | undefined;
}

export function signInRoutes(deps: SignInDeps): readonly Route[] {
  // Per request: the auth, the key and the credentials exist once the boot is over, not at import.
  const legs = (grants: typeof grantsFor = grantsFor) =>
    identityProviderRoutes(deps.auth(), {
      providers: [deps.provider()],
      baseUrl: deps.baseUrl,
      secret: deps.secret(),
      successPath: DECK_PATH,
      resolveGrants: grants,
    });

  const callback = async (request: UltimateRequest, ctx: RequestContext): Promise<Response> => {
    let person: OAuthGrants | undefined;
    const signIn = legs(async (identity) => {
      person = await grantsFor(identity);
      return person;
    });
    const response = await signIn.callback.handle(unmarked(request.raw));
    if (response.status < 400) {
      if (person?.externalId != null) {
        response.headers.append('set-cookie', whoCookie(person.externalId));
      }
      await endOther(request, ctx, person?.orgId);
      // A sweep that fails must not cost somebody their sign-in: the next one does it again.
      await sweepSessions(deps.auth()).catch((error: unknown) => {
        logger.warn('hub.sessions.sweep_failed', { detail: renderThrowable(error) });
      });
    }
    return await toBrowser(response);
  };

  /**
   * Somebody else was signed in here and did not sign out: that ends now, and with it the messages
   * this device got for them. The same person's older session may go on, it carries theirs.
   */
  const endOther = async (
    request: UltimateRequest,
    ctx: RequestContext,
    now: string | null | undefined,
  ): Promise<void> => {
    const auth = deps.auth();
    const token = readSessionCookie(request.raw, auth.sessions.policy);
    if (token === null || isAnonymous(ctx.actor) || ctx.actor.orgId === now) return;
    await logout(auth, token);
  };

  const signOut = async (request: UltimateRequest): Promise<Response> => {
    const auth = deps.auth();
    const token = readSessionCookie(request.raw, auth.sessions.policy);
    if (token !== null && token !== '') await logout(auth, token);
    const headers = new Headers({ location: '/', 'cache-control': 'no-store' });
    headers.append('set-cookie', nobodyCookie());
    for (const [name, value] of signOutHeaders({ session: auth.sessions.policy })) {
      headers.append(name, value);
    }
    return new Response(null, { status: 303, headers });
  };

  const start = async (request: UltimateRequest): Promise<Response> =>
    await toBrowser(await legs().start.handle(request.raw));

  const meta = { auth: 'public', rateLimit: 'sign-in', rateLimitBucket: BUCKET } as const;
  const { captcha } = deps;
  const checked = (asks: Captcha): Route => ({
    method: 'POST',
    path: START_PATH,
    meta: { ...meta, name: `auth.${PROVIDER}.checked` },
    async handler(request, ctx) {
      const why = await asks.refuses(await request.bodyRaw(), ctx.ip);
      return toScript(why === null ? await start(request) : refused(why));
    },
  });

  return [
    {
      method: 'GET',
      path: START_PATH,
      meta: { ...meta, name: `auth.${PROVIDER}.start` },
      // A link has no token: whoever follows one is asked on the sign-in page first.
      handler: captcha === undefined ? start : () => refused('check'),
    },
    ...(captcha === undefined ? [] : [checked(captcha)]),
    {
      method: 'GET',
      path: CALLBACK_PATH,
      meta: { ...meta, name: `auth.${PROVIDER}.callback` },
      handler: callback,
    },
    {
      method: 'POST',
      path: SIGN_OUT_PATH,
      // Public: signing out twice is no error. A form on another site is refused by the CSRF stage.
      meta: { auth: 'public', name: 'auth.sign-out' },
      handler: signOut,
    },
  ];
}
