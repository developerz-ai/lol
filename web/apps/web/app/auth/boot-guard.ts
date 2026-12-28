// Settings that are there but no good. A missing one is refused before this, by `envSchema`
// (`requiredIn`), which names every key at once. Run by the container's entry, for the web role.
import { missingCaptchaKey } from '../../shared/captcha';
import { DEV_SIGNING_KEY, readKeys } from '../keys/signing';
import { isLocal } from '../origin';
import { HubNotReadyError } from './errors';

type ProcessEnv = Readonly<Record<string, string | undefined>>;

/** What seals the sign-in's cookie: 32 bytes, as `openssl rand -hex 32` gives twice over. */
const SECRET_BYTES = 32;

const messageOf = (error: unknown): string =>
  error instanceof Error && 'cause' in error ? String(error.cause) : String(error);

async function problemsOf(env: ProcessEnv): Promise<readonly string[]> {
  const problems: string[] = [];
  const url = env.APP_URL ?? '';
  if (!URL.canParse(url) || new URL(url).protocol !== 'https:') {
    problems.push('APP_URL is not an https address');
  }
  if (new TextEncoder().encode(env.SESSION_SECRET ?? '').length < SECRET_BYTES) {
    problems.push(`SESSION_SECRET is shorter than ${SECRET_BYTES} bytes`);
  }
  if ([env.HUB_SIGNING_KEY, env.HUB_SIGNING_KEY_OTHER].includes(DEV_SIGNING_KEY)) {
    problems.push('HUB_SIGNING_KEY is the development key, which anybody can make');
  }
  const captcha = missingCaptchaKey(env);
  if (captcha !== undefined) problems.push(captcha);
  await readKeys(env, false).catch((error: unknown) => problems.push(messageOf(error)));
  return problems;
}

/** Throws `X_LOL_HUB_NOT_READY` with everything that is wrong, or returns. */
export async function assertBootable(env: ProcessEnv): Promise<void> {
  if ((env.ROLE ?? 'web') !== 'web' || isLocal(env)) return;
  const problems = await problemsOf(env);
  if (problems.length > 0) throw new HubNotReadyError({ problems });
}
