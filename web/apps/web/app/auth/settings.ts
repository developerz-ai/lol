// The addresses of signing in and out, and how long a session lives.
export const PROVIDER = 'github';
export const START_PATH = '/auth/sso/github';
/** What the GitHub App has as its callback URL. */
export const CALLBACK_PATH = '/auth/sso/github/callback';
export const SIGN_OUT_PATH = '/auth/sign-out';
export const SIGN_IN_PATH = '/sign-in';
export const DECK_PATH = '/deck';

const DAY_MS = 24 * 60 * 60 * 1000;

/** 90 days from the last use. */
export const IDLE_MS = 90 * DAY_MS;

export const SESSION_POLICY = {
  idleTtlMs: IDLE_MS,
  // Written forward once a day, so "last use" is right to a day without a write per request.
  idleSlideMs: DAY_MS,
  // The framework wants an end that use does not move. A person who comes back every week is not
  // to be signed out, so it lies ten years off.
  absoluteTtlMs: 3650 * DAY_MS,
} as const;

/** Browsers keep no cookie longer than 400 days, so the deck renews it (`renewCookie`). */
export const COOKIE_MAX_AGE_S = 400 * 24 * 60 * 60;
