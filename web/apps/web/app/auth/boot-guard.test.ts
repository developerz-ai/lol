import { expect, unitTest } from '@ultimat3/testing';
import { DEV_SIGNING_KEY } from '../keys/signing';
import { assertBootable } from './boot-guard';

const pair = (await crypto.subtle.generateKey('Ed25519', true, ['sign'])) as CryptoKeyPair;
const key = Buffer.from(await crypto.subtle.exportKey('pkcs8', pair.privateKey)).toString('base64');

const GOOD = {
  ULTIMATE_ENV: 'production',
  ROLE: 'web',
  APP_URL: 'https://hub.example.com',
  SESSION_SECRET: 'x'.repeat(32),
  HUB_SIGNING_KEY: key,
};

const problemsOf = (env: Record<string, string>): Promise<string> =>
  assertBootable(env).then(
    () => 'starts',
    (error: Error) => String(error.cause),
  );

unitTest('everything that is wrong is said at once', async () => {
  const problems = await problemsOf({
    ...GOOD,
    APP_URL: 'http://hub.example.com',
    SESSION_SECRET: 'short',
    HUB_SIGNING_KEY: 'nonsense',
  });
  expect(problems).toContain('APP_URL');
  expect(problems).toContain('SESSION_SECRET');
  expect(problems).toContain('HUB_SIGNING_KEY');
  expect(problems).not.toContain('nonsense');
});

unitTest('the development key signs nothing in a deployment, in neither place', async () => {
  expect(await problemsOf({ ...GOOD, HUB_SIGNING_KEY: DEV_SIGNING_KEY })).toContain('development');
  expect(await problemsOf({ ...GOOD, HUB_SIGNING_KEY_OTHER: DEV_SIGNING_KEY })).toContain(
    'development',
  );
});

unitTest(
  'one of hCaptcha’s keys without the other does not start, and says which is missing',
  async () => {
    const [site, secret] = [{ HCAPTCHA_SITE_KEY: 'site' }, { HCAPTCHA_SECRET: 'a word' }];
    expect(await problemsOf({ ...GOOD, ...site })).toContain('HCAPTCHA_SECRET is missing');
    const problems = await problemsOf({ ...GOOD, ...secret });
    expect(problems).toContain('HCAPTCHA_SITE_KEY is missing');
    expect(problems).not.toContain('a word');
    expect(await problemsOf({ ...GOOD, ...site, ...secret })).toBe('starts');
  },
);

unitTest('an environment nobody named is a deployed one', async () => {
  const { ULTIMATE_ENV: _, ...unnamed } = GOOD;
  expect(await problemsOf({ ...unnamed, SESSION_SECRET: '' })).toContain('SESSION_SECRET');
});

unitTest('good settings start; a laptop and the migration need none', async () => {
  expect(await problemsOf(GOOD)).toBe('starts');
  expect(await problemsOf({ ULTIMATE_ENV: 'development' })).toBe('starts');
  expect(await problemsOf({ ULTIMATE_ENV: 'production', ROLE: 'migrate' })).toBe('starts');
});
