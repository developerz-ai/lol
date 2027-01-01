import type { VerifiedIdentity } from '@ultimat3/auth';
import { frozenClock } from '@ultimat3/core';
import { expect, unitTest } from '@ultimat3/testing';
import { addressOf, githubProvider, personOf } from './github';

const clock = frozenClock('2026-12-25T12:00:00.000Z');
const replay = { claim: async () => true, purgeExpired: async () => 0 };
const callbackUrl = 'https://hub.example.com/auth/sso/github/callback';

/** GitHub's three endpoints, and the list of what was asked. */
function fakeGithub(user: unknown) {
  const asked: string[] = [];
  const provider = githubProvider({
    credentials: () => ({ clientId: 'id', clientSecret: 'secret' }),
    fetch: async (url) => {
      asked.push(url);
      if (url.endsWith('/access_token')) {
        return Response.json({ access_token: 'token', token_type: 'bearer', expires_in: 28_800 });
      }
      // What an app without the mail permission is told.
      if (url.endsWith('/user/emails')) return new Response('{}', { status: 403 });
      return Response.json(user);
    },
  });
  return { provider, asked };
}

async function signIn(user: unknown): Promise<{ identity: VerifiedIdentity; asked: string[] }> {
  const { provider, asked } = fakeGithub(user);
  const { state, location } = await provider.begin({ callbackUrl, clock });
  const params = { code: 'code', state: new URL(location).searchParams.get('state') ?? '' };
  return {
    identity: await provider.complete({ state, params, callbackUrl, clock, replay }),
    asked,
  };
}

const refusal = (work: Promise<unknown>): Promise<unknown> =>
  work.then(
    () => 'no refusal',
    (error: unknown) => error,
  );

unitTest('an answer without a login is no person', async () => {
  const { identity } = await signIn({ id: 7 });
  expect(await refusal(personOf(identity))).toBeUltimateError('X_LOL_GITHUB_PROFILE');
});

// The id is the account: what reads as a number in two ways would be two people, or nobody.
unitTest('an id that is no number of GitHub is no person', async () => {
  const { identity } = await signIn({ id: 7, login: 'octocat' });
  for (const providerAccountId of ['0', '07', '-7', '7.5', '1e21', 'octocat', ' 7', '']) {
    const odd = { ...identity, profile: { ...identity.profile, providerAccountId } };
    expect(await refusal(personOf(odd))).toBeUltimateError('X_LOL_GITHUB_PROFILE');
  }
});

unitTest('GitHub is never asked for mail addresses, and none is kept', async () => {
  const { identity, asked } = await signIn({
    id: 583231,
    login: 'octocat',
    name: null,
    email: 'public@example.com',
    avatar_url: 'https://avatars.githubusercontent.com/u/583231',
  });
  expect(asked).toEqual([
    'https://github.com/login/oauth/access_token',
    'https://api.github.com/user',
  ]);
  expect(identity.profile.email).toBe(addressOf('583231'));
  expect(await personOf(identity)).toEqual({
    id: '583231',
    login: 'octocat',
    name: 'octocat',
    avatar: 'https://avatars.githubusercontent.com/u/583231',
  });
});

unitTest('a picture that is not on https is left out, a long name is cut', async () => {
  const { identity } = await signIn({
    id: 7,
    login: 'ada',
    name: 'a'.repeat(500),
    avatar_url: 'http://example.com/a.png',
  });
  const person = await personOf(identity);
  expect(person.avatar).toBeNull();
  expect(person.name).toHaveLength(200);
});

unitTest('the browser is sent to GitHub, and to the stand-in only where one is named', async () => {
  const { provider } = fakeGithub({});
  const real = await provider.begin({ callbackUrl, clock });
  expect(real.location).toStartWith('https://github.com/login/oauth/authorize?');
  const dev = githubProvider({
    credentials: () => ({ clientId: 'dev', clientSecret: 'dev' }),
    fetch: async () => new Response(),
    authorizeUrl: 'http://localhost:4300/_dev/github',
  });
  expect((await dev.begin({ callbackUrl, clock })).location).toStartWith(
    'http://localhost:4300/_dev/github?',
  );
});
