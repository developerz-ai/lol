// The two JWT operations the hub needs, over its own keys and one algorithm. No library: a general
// one brings the choice of algorithm, which is where JWT goes wrong.
import type { HubKeys } from './signing';

export interface Claims {
  readonly iss: string;
  readonly aud: string;
  readonly sub: string;
  /** Seconds since the epoch. */
  readonly iat: number;
  readonly exp: number;
}

const encode = (value: unknown): string => Buffer.from(JSON.stringify(value)).toString('base64url');

const decode = (part: string): Record<string, unknown> | null => {
  try {
    const value: unknown = JSON.parse(Buffer.from(part, 'base64url').toString('utf8'));
    return typeof value === 'object' && value !== null && !Array.isArray(value)
      ? (value as Record<string, unknown>)
      : null;
  } catch {
    return null;
  }
};

export async function signJwt<C extends Claims>(keys: HubKeys, claims: C): Promise<string> {
  const { sign, jwk } = keys.signs;
  const body = `${encode({ alg: 'EdDSA', typ: 'JWT', kid: jwk.kid })}.${encode(claims)}`;
  const signature = await crypto.subtle.sign('Ed25519', sign, new TextEncoder().encode(body));
  return `${body}.${Buffer.from(signature).toString('base64url')}`;
}

export interface Expected {
  readonly iss: string;
  readonly aud: string;
  readonly nowMs: number;
}

/** The claims of a token this hub signed for `aud`, or `null`: which check failed is nobody's business. */
export async function verifyJwt(
  keys: HubKeys,
  token: string,
  expected: Expected,
): Promise<(Record<string, unknown> & Claims) | null> {
  const [head, body, signature, rest] = token.split('.');
  if (head === undefined || body === undefined || signature === undefined || rest !== undefined) {
    return null;
  }
  const header = decode(head);
  const key = keys.all.find(({ jwk }) => jwk.kid === header?.kid);
  if (header?.alg !== 'EdDSA' || key === undefined) return null;
  const good = await crypto.subtle.verify(
    'Ed25519',
    key.verify,
    Buffer.from(signature, 'base64url'),
    new TextEncoder().encode(`${head}.${body}`),
  );
  const claims = good ? decode(body) : null;
  if (claims === null) return null;
  const { iss, aud, sub, iat, exp } = claims;
  if (iss !== expected.iss || aud !== expected.aud) return null;
  if (typeof sub !== 'string' || typeof iat !== 'number' || typeof exp !== 'number') return null;
  return exp * 1000 > expected.nowMs ? { ...claims, iss, aud, sub, iat, exp } : null;
}
