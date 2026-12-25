import { defineError } from '@ultimat3/core/page';

export const GithubProfileError = defineError({
  code: 'X_LOL_GITHUB_PROFILE',
  title: 'GitHub did not say who signed in',
  status: 502,
  cause: () => 'the answer of api.github.com/user holds no numeric id or no login',
  fix: () =>
    'curl -s https://api.github.com/users/octocat   # shows both fields when GitHub is well; then sign in again',
});

export const AccountGoneError = defineError({
  code: 'X_LOL_ACCOUNT_GONE',
  title: 'this account was deleted',
  status: 401,
  cause: () => 'the session is live, and the person it belongs to has no row',
  fix: () => 'open /sign-in   # signing in again makes a new account',
});

export const HubNotReadyError = defineError<{ readonly problems: readonly string[] }>({
  code: 'X_LOL_HUB_NOT_READY',
  title: 'the hub refuses to start with these settings',
  status: 500,
  cause: ({ problems }) => problems.join('; '),
  fix: () => 'less .env.example   # what each key is for and how to make its value',
});
