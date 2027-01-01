// A hub for tests: signs tokens with a key pair of its own and serves the public half.
import type { Fetch } from '../providers/models';

export const HUB = 'https://lol.example.com';
export const RELAY = 'https://relay.example.com';

const encode = (value: unknown): string => Buffer.from(JSON.stringify(value)).toString('base64url');

export interface TestHub {
  readonly fetch: Fetch;
  /** How often its keys were asked for. */
  asked: number;
  down: boolean;
  /** It answers once this is over. */
  slow: Promise<void>;
  token(claims?: Record<string, unknown>, head?: Record<string, unknown>): Promise<string>;
  /** Signs with a new key from now on; the old one is gone from the list. */
  rotate(): Promise<void>;
}

export const makeHub = async (now: () => number): Promise<TestHub> => {
  const generate = () => crypto.subtle.generateKey('Ed25519', true, ['sign', 'verify']);
  let pair = await generate();
  let kid = 'k1';
  const hub: TestHub = {
    asked: 0,
    down: false,
    slow: Promise.resolve(),
    async fetch(url) {
      if (url !== `${HUB}/.well-known/jwks.json`) return new Response(null, { status: 404 });
      hub.asked += 1;
      await hub.slow;
      if (hub.down) return new Response(null, { status: 503 });
      const jwk = await crypto.subtle.exportKey('jwk', pair.publicKey);
      // And one of a kind that the relay does not know, as a hub of later may have.
      const other = { kty: 'RSA', kid: 'other', alg: 'RS256', n: 'AQAB', e: 'AQAB' };
      return Response.json({ keys: [other, { ...jwk, kid, use: 'sig', alg: 'EdDSA' }] });
    },
    async token(claims = {}, head = {}) {
      const body = {
        iss: HUB,
        aud: RELAY,
        sub: 'gh:1',
        login: 'ann',
        name: 'Ann',
        avatar: null,
        iat: Math.floor(now() / 1000),
        exp: Math.floor(now() / 1000) + 3600,
        ...claims,
      };
      const signed = `${encode({ alg: 'EdDSA', typ: 'JWT', kid, ...head })}.${encode(body)}`;
      const bytes = await crypto.subtle.sign(
        'Ed25519',
        pair.privateKey,
        new TextEncoder().encode(signed),
      );
      return `${signed}.${Buffer.from(bytes).toString('base64url')}`;
    },
    async rotate() {
      pair = await generate();
      kid = `${kid}x`;
    },
  };
  return hub;
};
