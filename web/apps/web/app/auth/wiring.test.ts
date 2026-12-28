import { expect, unitTest } from '@ultimat3/testing';
import { devGithubFetch } from '../../dev/github';
import { HubNotReadyError } from './errors';
import { captchaOf, githubOptions } from './wiring';

unitTest('the real GitHub is asked with the app’s own credentials, or not at all', () => {
  const { credentials, fetch: send, authorizeUrl } = githubOptions(false);
  expect(authorizeUrl).toBeUndefined();
  expect(send).toBe(fetch);
  const held = { id: process.env.GITHUB_CLIENT_ID, secret: process.env.GITHUB_CLIENT_SECRET };
  try {
    process.env.GITHUB_CLIENT_ID = '';
    process.env.GITHUB_CLIENT_SECRET = '';
    expect(credentials).toThrow();
    process.env.GITHUB_CLIENT_ID = 'app';
    process.env.GITHUB_CLIENT_SECRET = 'word';
    expect(credentials()).toEqual({ clientId: 'app', clientSecret: 'word' });
  } finally {
    process.env.GITHUB_CLIENT_ID = held.id ?? '';
    process.env.GITHUB_CLIENT_SECRET = held.secret ?? '';
  }
});

unitTest('the made-up one never leaves this machine', async () => {
  const { authorizeUrl, credentials, fetch: send } = githubOptions(true);
  expect(authorizeUrl).toBe('http://localhost:4300/_dev/github');
  expect(credentials()).toEqual({ clientId: 'dev', clientSecret: 'dev' });
  expect(send).toBe(devGithubFetch);
  expect((await send('https://api.github.com/user/emails', {})).status).toBe(404);
});

unitTest('there is a check with both keys, none without, and no start with one', () => {
  expect(captchaOf({})).toBeUndefined();
  expect(captchaOf({ HCAPTCHA_SITE_KEY: 'site', HCAPTCHA_SECRET: 'word' })).toBeDefined();
  expect(() => captchaOf({ HCAPTCHA_SITE_KEY: 'site' })).toThrow(HubNotReadyError);
  expect(() => captchaOf({ HCAPTCHA_SECRET: 'word' })).toThrow(HubNotReadyError);
});
