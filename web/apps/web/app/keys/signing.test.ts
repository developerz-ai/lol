import { expect, unitTest } from '@ultimat3/testing';
import { DEV_SIGNING_KEY, readKeys } from './signing';

/** A key as the command in `.env.example` makes it. */
const freshKey = async (): Promise<string> => {
  const pair = await crypto.subtle.generateKey('Ed25519', true, ['sign', 'verify']);
  const der = await crypto.subtle.exportKey('pkcs8', (pair as CryptoKeyPair).privateKey);
  return Buffer.from(der).toString('base64');
};

const refusal = async (work: Promise<unknown>): Promise<unknown> =>
  await work.then(
    () => 'no refusal',
    (error: unknown) => error,
  );

unitTest('a deployed hub without a key does not start on the development one', async () => {
  const error = await refusal(readKeys({ HUB_SIGNING_KEY: ' ' }, false));
  expect(error).toBeUltimateError('X_LOL_SIGNING_KEY');
  expect(String(error)).toContain('HUB_SIGNING_KEY');
});

unitTest(
  'a value that is no Ed25519 key is refused, and never repeated in the message',
  async () => {
    const wrong = Buffer.alloc(48, 7).toString('base64');
    for (const value of ['not a key', wrong]) {
      const error = await refusal(readKeys({ HUB_SIGNING_KEY: value }, false));
      expect(error).toBeUltimateError('X_LOL_SIGNING_KEY');
      expect(JSON.stringify(error) + String(error)).not.toContain(value);
    }
    const other = { HUB_SIGNING_KEY: await freshKey(), HUB_SIGNING_KEY_OTHER: 'nonsense' };
    expect(await refusal(readKeys(other, false))).toBeUltimateError('X_LOL_SIGNING_KEY');
  },
);

unitTest('development signs with the same key at every start', async () => {
  const [one, two] = await Promise.all([readKeys({}, true), readKeys({}, true)]);
  expect(one.signs.jwk.kid).toBe(two.signs.jwk.kid);
  expect(one.signs.jwk.kid).toBe(
    (await readKeys({ HUB_SIGNING_KEY: DEV_SIGNING_KEY }, false)).signs.jwk.kid,
  );
});

unitTest('two keys are published and the first signs; the same one twice is one', async () => {
  const [first, next] = await Promise.all([freshKey(), freshKey()]);
  const before = await readKeys({ HUB_SIGNING_KEY: first, HUB_SIGNING_KEY_OTHER: next }, false);
  const after = await readKeys({ HUB_SIGNING_KEY: next, HUB_SIGNING_KEY_OTHER: first }, false);
  expect(before.all).toHaveLength(2);
  expect(before.all[0]).toBe(before.signs);
  // Swapped: what signs now was already published, so no relay meets an unknown key.
  expect(before.all.map(({ jwk }) => jwk.kid)).toContain(after.signs.jwk.kid);
  const twice = await readKeys({ HUB_SIGNING_KEY: first, HUB_SIGNING_KEY_OTHER: first }, false);
  expect(twice.all).toHaveLength(1);
});

unitTest('what is published holds no secret', async () => {
  const { signs } = await readKeys({}, true);
  expect(Object.keys(signs.jwk).sort()).toEqual(['alg', 'crv', 'kid', 'kty', 'use', 'x']);
});
