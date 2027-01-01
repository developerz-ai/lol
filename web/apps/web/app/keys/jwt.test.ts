import { expect, unitTest } from '@ultimat3/testing';
import { signJwt, verifyJwt } from './jwt';
import { readKeys } from './signing';

const keys = await readKeys({}, true);
const NOW = 1_800_000_000;
const claims = {
  iss: 'https://hub.example.com',
  aud: 'https://a.example.com',
  sub: 'gh:1',
  iat: NOW,
  exp: NOW + 60,
};
const expected = { iss: claims.iss, aud: claims.aud, nowMs: NOW * 1000 };
const part = (value: unknown): string => Buffer.from(JSON.stringify(value)).toString('base64url');

unitTest('a token for somebody else, from somebody else, or too old is nobody', async () => {
  const token = await signJwt(keys, claims);
  expect(await verifyJwt(keys, token, { ...expected, aud: 'https://b.example.com' })).toBeNull();
  expect(await verifyJwt(keys, token, { ...expected, iss: 'https://evil.example.com' })).toBeNull();
  expect(await verifyJwt(keys, token, { ...expected, nowMs: claims.exp * 1000 })).toBeNull();
});

unitTest('a changed, unsigned or foreign token is nobody', async () => {
  const [head = '', body = '', signature = ''] = (await signJwt(keys, claims)).split('.');
  const { kid } = keys.signs.jwk;
  const forged = [
    `${head}.${part({ ...claims, sub: 'gh:2' })}.${signature}`,
    `${part({ alg: 'none', kid })}.${body}.`,
    `${part({ alg: 'HS256', kid })}.${body}.${signature}`,
    `${part({ alg: 'EdDSA', kid: 'another' })}.${body}.${signature}`,
    `${head}.${body}`,
    `${head}.${body}.${signature}.more`,
    'not.a.token',
    '',
  ];
  for (const token of forged) {
    expect({ token, claims: await verifyJwt(keys, token, expected) }).toEqual({
      token,
      claims: null,
    });
  }
});

unitTest(
  'a token that names another algorithm is nobody, although its signature is good',
  async () => {
    const { sign, jwk } = keys.signs;
    for (const alg of ['none', 'HS256', 'ES256', undefined]) {
      const signed = `${part({ alg, kid: jwk.kid })}.${part(claims)}`;
      const bytes = await crypto.subtle.sign('Ed25519', sign, new TextEncoder().encode(signed));
      const token = `${signed}.${Buffer.from(bytes).toString('base64url')}`;
      expect({ alg, claims: await verifyJwt(keys, token, expected) }).toEqual({
        alg,
        claims: null,
      });
    }
  },
);

unitTest('claims of the wrong kind are nobody, although signed', async () => {
  const odd = { ...claims, exp: 'later' } as unknown as typeof claims;
  expect(await verifyJwt(keys, await signJwt(keys, odd), expected)).toBeNull();
});

unitTest('its own token comes back whole, whichever published key signed it', async () => {
  const token = await signJwt(keys, { ...claims, login: 'ada' });
  expect(await verifyJwt(keys, token, expected)).toEqual({ ...claims, login: 'ada' });
  const pair = (await crypto.subtle.generateKey('Ed25519', true, ['sign'])) as CryptoKeyPair;
  const next = Buffer.from(await crypto.subtle.exportKey('pkcs8', pair.privateKey)).toString(
    'base64',
  );
  const dev = Buffer.from(await crypto.subtle.exportKey('pkcs8', keys.signs.sign)).toString(
    'base64',
  );
  const swapped = await readKeys({ HUB_SIGNING_KEY: next, HUB_SIGNING_KEY_OTHER: dev }, false);
  expect(await verifyJwt(swapped, token, expected)).not.toBeNull();
});
