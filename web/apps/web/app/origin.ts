// Where this hub lives, as everybody else writes it: the issuer of its tokens, the address GitHub
// returns to. From the environment, never from the request, whose Host header is the caller's word.
import { tryResolveEnvironment } from '@ultimat3/core';
import { env } from '../../../app.config';

type ProcessEnv = Readonly<Record<string, string | undefined>>;

/** Only where development is named: a process that names no environment is a deployed one. */
export const isDevelopment = (processEnv: ProcessEnv = process.env): boolean =>
  tryResolveEnvironment({ env: processEnv, fallback: 'production' }) === 'development';

/** No key, no push pair and no GitHub are needed here: development, and `bun test`. */
export const isLocal = (processEnv: ProcessEnv = process.env): boolean => {
  const name = tryResolveEnvironment({ env: processEnv, fallback: 'production' });
  return name === 'development' || name === 'test';
};

export const originOf = (appUrl: string | undefined, port: number): string =>
  appUrl === undefined || appUrl === '' ? `http://localhost:${port}` : new URL(appUrl).origin;

/** Without APP_URL it is this machine's own; `boot-guard.ts` lets no deployed process get there. */
export const hubOrigin = originOf(env.APP_URL, env.PORT);
