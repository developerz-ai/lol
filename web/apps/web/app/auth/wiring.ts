// Sign-in as this process runs it: the real GitHub, or under `x dev` without a GitHub App a
// made-up one. Anywhere else a missing app is refused at the boot (`boot-guard.ts`).
import { oauthCredentials } from '@ultimat3/auth';
import type { Route } from '@ultimat3/http';
import { env } from '../../../../app.config';
import {
  DEV_AUTHORIZE_PATH,
  DEV_CREDENTIALS,
  devGithubFetch,
  devGithubRoute,
} from '../../dev/github';
import { hubOrigin, isDevelopment } from '../origin';
import { appAuth } from './auth';
import { type GithubOptions, githubProvider } from './github';
import { signInRoutes } from './routes';
import { PROVIDER } from './settings';

const standIn = isDevelopment() && (env.GITHUB_CLIENT_ID ?? '') === '';

/** `made`: the made-up GitHub of `x dev`. */
export const githubOptions = (made: boolean): GithubOptions =>
  made
    ? {
        credentials: () => DEV_CREDENTIALS,
        fetch: devGithubFetch,
        authorizeUrl: `${hubOrigin}${DEV_AUTHORIZE_PATH}`,
      }
    : { credentials: () => oauthCredentials(PROVIDER, process.env), fetch };

export const authRoutes: readonly Route[] = [
  ...signInRoutes({
    auth: appAuth,
    provider: () => githubProvider(githubOptions(standIn)),
    baseUrl: hubOrigin,
    secret: () => env.SESSION_SECRET,
  }),
  ...(standIn ? [devGithubRoute] : []),
];
