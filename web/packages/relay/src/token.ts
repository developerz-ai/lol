// The hub's token: an EdDSA JWT that names a GitHub user and this relay.
import type { Me, Millis } from '@web/protocol';
import { readBounded } from './bounded';
import { refuse } from './problem';

export interface Identity {
  readonly me: Me;
  /** When the token runs out. */
  readonly until: Millis;
}

export interface Verifier {
  /** Throws `bad_token`. */
  verify(token: string): Promise<Identity>;
}

export interface VerifierOptions {
  /** The hub's origin: `iss`, and where its keys are. */
  readonly hub: string;
  /** This relay's public origin. */
  readonly audience: string;
  readonly now: () => Millis;
  readonly fetch?: (url: string, init: RequestInit) => Promise<Response>;
}

const SKEW = 60_000;
/** So long a key still counts that the hub has taken back, as it leaked. */
const KEYS_LIVE = 10 * 60_000;
/** An unknown `kid` asks the hub again, but not more often than this. */
const KEYS_PAUSE = 60_000;
/** After it gave no answer: it may be back in a moment, and until then nobody new gets in. */
const FAILED_PAUSE = 2_000;
const KEYS_BYTES = 64 * 1024;

const bad = (why: string, fix = 'Reload the page.') =>
  refuse('bad_token', `The sign-in was not accepted: ${why}.`, fix);

const isText = (value: unknown): value is string => typeof value === 'string' && value !== '';

const readPart = (part: string | undefined): Record<string, unknown> => {
  try {
    const value: unknown = JSON.parse(Buffer.from(part ?? '', 'base64url').toString('utf8'));
    if (typeof value === 'object' && value !== null) return value as Record<string, unknown>;
  } catch {
    // Not JSON: told below as any other broken token.
  }
  throw bad('it is not a token');
};

export const hubVerifier = (options: VerifierOptions): Verifier => {
  const { hub, audience, now } = options;
  const get = options.fetch ?? fetch;
  let keys = new Map<string, CryptoKey>();
  let askAgainAt = Number.NEGATIVE_INFINITY;
  let loadedAt = Number.NEGATIVE_INFINITY;
  /** Looks one after the other that gave no keys. */
  let failed = 0;
  let asking: Promise<void> | null = null;

  const load = async (): Promise<void> => {
    const response = await get(`${hub}/.well-known/jwks.json`, {
      signal: AbortSignal.timeout(10_000),
      redirect: 'error',
    });
    if (!response.ok) throw bad(`the hub answers ${response.status}`);
    const body: unknown = JSON.parse(await readBounded(response, KEYS_BYTES));
    const list = (body as { keys?: unknown } | null)?.keys;
    const next = new Map<string, CryptoKey>();
    for (const jwk of Array.isArray(list) ? (list as (JsonWebKey & { kid?: unknown })[]) : []) {
      if (jwk.kty !== 'OKP' || jwk.crv !== 'Ed25519' || !isText(jwk.kid)) continue;
      const { kty, crv, x } = jwk;
      const key = { kty, crv, ...(x === undefined ? {} : { x }) };
      next.set(jwk.kid, await crypto.subtle.importKey('jwk', key, 'Ed25519', false, ['verify']));
    }
    keys = next;
    loadedAt = now();
  };

  const ask = async (): Promise<void> => {
    try {
      await load();
      failed = 0;
      askAgainAt = now() + KEYS_PAUSE;
    } catch (thrown) {
      askAgainAt = now() + Math.min(KEYS_PAUSE, FAILED_PAUSE * 2 ** failed);
      failed += 1;
      throw thrown;
    } finally {
      asking = null;
    }
  };

  const keyOf = async (kid: string): Promise<CryptoKey> => {
    const known = keys.get(kid);
    if (known !== undefined && now() - loadedAt < KEYS_LIVE) return known;
    if (asking === null && now() >= askAgainAt) asking = ask();
    // Why it failed is nothing to whoever waits: that it did is in `failed`.
    await asking?.catch(() => undefined);
    // While the hub is down a key it gave before still counts, any other is unknown.
    const found = keys.get(kid);
    if (found !== undefined) return found;
    throw bad(failed > 0 ? 'the hub does not answer' : 'its key is unknown');
  };

  return {
    async verify(token) {
      const [head, body, signature, ...more] = token.split('.');
      if (!isText(head) || !isText(body) || !isText(signature) || more.length > 0) {
        throw bad('it is not a token');
      }
      const { alg, kid } = readPart(head);
      if (alg !== 'EdDSA' || !isText(kid)) throw bad('it is not signed as the hub signs');
      const signed = await crypto.subtle.verify(
        'Ed25519',
        await keyOf(kid),
        Buffer.from(signature, 'base64url'),
        new TextEncoder().encode(`${head}.${body}`),
      );
      if (!signed) throw bad('its signature is wrong');
      const claims = readPart(body);
      if (claims.iss !== hub) throw bad('another hub made it');
      if (claims.aud !== audience) {
        throw bad('it is for another address', `The address of this relay is ${audience}.`);
      }
      const exp = claims.exp;
      if (typeof exp !== 'number' || !(exp * 1000 > now() - SKEW)) throw bad('it ran out');
      const { sub, login, name, avatar } = claims;
      if (!isText(sub) || !/^gh:\d+$/.test(sub) || !isText(login)) throw bad('it names nobody');
      return {
        me: {
          uid: sub,
          login,
          name: isText(name) ? name : login,
          avatar: isText(avatar) ? avatar : null,
        },
        until: exp * 1000,
      };
    },
  };
};
