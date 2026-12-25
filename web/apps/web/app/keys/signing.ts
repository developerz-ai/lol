// The hub's Ed25519 keys: one signs, up to two are published. A relay reads the public halves at
// /.well-known/jwks.json. To change the key, publish the next one first (HUB_SIGNING_KEY_OTHER),
// then swap the two, so that no relay ever meets a signature it cannot look up.
import { SigningKeyError } from './errors';

const ALG = 'Ed25519';
/** An Ed25519 key in PKCS8 DER is this long, always. */
const PKCS8_BYTES = 48;

export interface PublicJwk {
  readonly kty: 'OKP';
  readonly crv: 'Ed25519';
  readonly x: string;
  readonly kid: string;
  readonly use: 'sig';
  readonly alg: 'EdDSA';
}

export interface HubKey {
  readonly sign: CryptoKey;
  readonly verify: CryptoKey;
  readonly jwk: PublicJwk;
}

export interface HubKeys {
  readonly signs: HubKey;
  /** All that are published, the one that signs first. */
  readonly all: readonly HubKey[];
}

export interface KeyEnv {
  readonly HUB_SIGNING_KEY?: string | undefined;
  readonly HUB_SIGNING_KEY_OTHER?: string | undefined;
}

/** What comes before the 32 secret bytes in every Ed25519 key in PKCS8 DER. */
const PKCS8_HEAD = '302e020100300506032b657004220420';

/**
 * Made from a sentence anybody can read here, so worthless outside one machine: what a development
 * or test process signs with when no key is set. Always the same, so a relay started beside it
 * trusts it over a restart. A deployed process refuses it (`boot-guard.ts`).
 */
export const DEV_SIGNING_KEY = Buffer.concat([
  Buffer.from(PKCS8_HEAD, 'hex'),
  new Bun.CryptoHasher('sha256').update('the development key of the lol hub').digest(),
]).toString('base64');

const base64url = (bytes: ArrayBuffer): string => Buffer.from(bytes).toString('base64url');

/** RFC 7638: a key's own fingerprint, so two replicas name it alike without being told. */
const thumbprint = async (x: string): Promise<string> =>
  base64url(
    await crypto.subtle.digest(
      'SHA-256',
      new TextEncoder().encode(JSON.stringify({ crv: ALG, kty: 'OKP', x })),
    ),
  );

export async function readKey(name: string, value: string): Promise<HubKey> {
  const der = Buffer.from(value.trim(), 'base64');
  if (der.length !== PKCS8_BYTES) {
    throw new SigningKeyError({ name, why: 'is not an Ed25519 key as PKCS8 DER in base64' });
  }
  let sign: CryptoKey;
  try {
    sign = await crypto.subtle.importKey('pkcs8', der, ALG, true, ['sign']);
  } catch {
    throw new SigningKeyError({ name, why: 'is 48 bytes long but not an Ed25519 key' });
  }
  const { x } = await crypto.subtle.exportKey('jwk', sign);
  if (x === undefined) throw new SigningKeyError({ name, why: 'has no public half' });
  const verify = await crypto.subtle.importKey('jwk', { kty: 'OKP', crv: ALG, x }, ALG, true, [
    'verify',
  ]);
  const kid = await thumbprint(x);
  return { sign, verify, jwk: { kty: 'OKP', crv: 'Ed25519', x, kid, use: 'sig', alg: 'EdDSA' } };
}

const filled = (value: string | undefined): string | undefined =>
  value === undefined || value.trim() === '' ? undefined : value;

/** `dev`: whether the published key may stand in for a missing one. */
export async function readKeys(env: KeyEnv, dev: boolean): Promise<HubKeys> {
  const first = filled(env.HUB_SIGNING_KEY) ?? (dev ? DEV_SIGNING_KEY : undefined);
  if (first === undefined)
    throw new SigningKeyError({ name: 'HUB_SIGNING_KEY', why: 'is not set' });
  const signs = await readKey('HUB_SIGNING_KEY', first);
  const other = filled(env.HUB_SIGNING_KEY_OTHER);
  if (other === undefined) return { signs, all: [signs] };
  const second = await readKey('HUB_SIGNING_KEY_OTHER', other);
  return { signs, all: second.jwk.kid === signs.jwk.kid ? [signs] : [signs, second] };
}
