// A key from a router without copying one: the OAuth 2.0 device grant (RFC 8628, found by
// RFC 8414), as `lol connect` does it (src/lol/app/connect.cpp, decisions 026 and 028). What the
// server says is not trusted: endpoints at the typed origin only, a plain https link, a key that
// can be nothing but a bearer token.
import type { Millis } from '@web/protocol';
import { readBounded } from '../bounded';
import { refuse } from '../problem';
import { isLocal } from './address';
import type { AskParts } from './models';

const GRANT = 'urn:ietf:params:oauth:grant-type:device_code';
const CLIENT = 'lol';
const ANSWER_BYTES = 64 * 1024;
const WITHIN = 30_000;
const KEY = /^[A-Za-z0-9\-._~+/=]{8,4096}$/;
const PLAIN = /^[!-~]+$/;

export interface SignIn {
  /** Where the member approves, and the code the page there shows or asks for. */
  readonly url: string;
  readonly code: string;
  readonly expiresAt: Millis;
  /** The key, once it is approved. Throws when it is denied or too late. */
  readonly key: Promise<string>;
}

export interface SignInParts extends AskParts {
  readonly now: () => Millis;
  readonly sleep: (millis: number, signal: AbortSignal) => Promise<void>;
  readonly version: string;
  /** What the router shows as the machine that asked. */
  readonly device: string;
}

type Body = Record<string, unknown>;

const failed = (origin: string, why: string) =>
  refuse(
    'sign_in_failed',
    `The sign-in at ${origin} did not work: ${why}.`,
    'Try again, or make a key in its console and enter it here.',
  );

const text = (body: Body, name: string): string => {
  const value = body[name];
  return typeof value === 'string' ? value : '';
};

const seconds = (body: Body, name: string, most: number): number => {
  const value = body[name];
  return typeof value === 'number' && value > 0 ? Math.min(value, most) : 0;
};

const request = async (
  parts: SignInParts,
  url: string,
  signal: AbortSignal,
  form?: Readonly<Record<string, string>>,
): Promise<{ readonly status: number; readonly body: Body }> => {
  const response = await parts.fetch(url, {
    method: form === undefined ? 'GET' : 'POST',
    headers: { accept: 'application/json' },
    ...(form === undefined ? {} : { body: new URLSearchParams(form) }),
    signal: AbortSignal.any([signal, AbortSignal.timeout(WITHIN)]),
    redirect: 'manual',
  });
  let body: Body = {};
  try {
    const value: unknown = JSON.parse(await readBounded(response, ANSWER_BYTES));
    if (typeof value === 'object' && value !== null) body = value as Body;
  } catch {
    // A web page, or too much: the status says what there is to say.
  }
  return { status: response.status, body };
};

const said = (answer: { readonly status: number; readonly body: Body }): string => {
  const words = text(answer.body, 'error_description') || text(answer.body, 'error');
  const line = words.replace(/\p{C}+/gu, ' ').trim();
  return line === '' ? `it answers ${answer.status}` : line.slice(0, 200);
};

const isGoodLink = (link: string): boolean => {
  const url = PLAIN.test(link) && link.length <= 512 ? URL.parse(link) : null;
  return (
    url !== null &&
    url.username === '' &&
    url.password === '' &&
    (url.protocol === 'https:' || (url.protocol === 'http:' && isLocal(url)))
  );
};

const endpointsOf = async (parts: SignInParts, base: URL, signal: AbortSignal) => {
  const { origin } = base;
  const none = () =>
    refuse('no_sign_in', `${origin} has no sign-in for lol.`, 'Enter a key for it instead.');
  let found: Awaited<ReturnType<typeof request>>;
  try {
    found = await request(parts, `${origin}/.well-known/oauth-authorization-server`, signal);
  } catch {
    throw refuse('unreachable', `${origin} does not answer.`, 'Check the address.');
  }
  if (found.status >= 502 && found.status <= 504) throw failed(origin, said(found));
  const grants = found.body.grant_types_supported;
  const device = text(found.body, 'device_authorization_endpoint');
  const token = text(found.body, 'token_endpoint');
  if (found.status !== 200 || !Array.isArray(grants) || !grants.includes(GRANT)) throw none();
  if (device === '' || token === '') throw none();
  for (const endpoint of [device, token]) {
    const there = URL.parse(endpoint);
    if (there?.origin !== origin) {
      throw refuse(
        'no_sign_in',
        `The sign-in of ${origin} is at another address.`,
        there === null ? undefined : `If that is the router's own address, enter ${there.origin}.`,
      );
    }
  }
  return { device, token };
};

/** Starts a sign-in; the wait for the approval goes on in `key` until `signal` ends it. */
export const signIn = async (
  parts: SignInParts,
  base: URL,
  profile: string,
  signal: AbortSignal,
): Promise<SignIn> => {
  const { origin } = base;
  await parts.dial(base.hostname);
  const at = await endpointsOf(parts, base, signal);
  let started: Awaited<ReturnType<typeof request>>;
  try {
    started = await request(parts, at.device, signal, {
      client_id: CLIENT,
      client_name: `lol relay ${parts.version}`.slice(0, 80),
      device_name: parts.device.slice(0, 80),
      profile: profile.slice(0, 80),
    });
  } catch {
    throw failed(origin, 'it stopped answering');
  }
  if (started.status !== 200) throw failed(origin, said(started));
  const { body } = started;
  const deviceCode = text(body, 'device_code');
  const code = text(body, 'user_code');
  const url = text(body, 'verification_uri_complete') || text(body, 'verification_uri');
  const lifetime = seconds(body, 'expires_in', 30 * 60);
  if (deviceCode === '' || deviceCode.length > 4096 || lifetime < 1) {
    throw failed(origin, 'its answer is not complete');
  }
  if (!PLAIN.test(code) || code.length > 32) throw failed(origin, 'its answer has no code to show');
  if (!isGoodLink(url)) throw failed(origin, 'the page it names is no plain https:// link');
  const expiresAt = parts.now() + lifetime * 1000;
  const every = seconds(body, 'interval', 60);
  const key = waitForKey(parts, {
    origin,
    url: at.token,
    deviceCode,
    expiresAt,
    interval: every < 1 ? 5 : every,
    signal,
  });
  return { url, code, expiresAt, key };
};

interface Wait {
  readonly origin: string;
  readonly url: string;
  readonly deviceCode: string;
  readonly expiresAt: Millis;
  readonly interval: number;
  readonly signal: AbortSignal;
}

const waitForKey = async (parts: SignInParts, wait: Wait): Promise<string> => {
  const { origin, signal } = wait;
  let interval = wait.interval * 1000;
  for (;;) {
    const left = Math.max(0, wait.expiresAt - parts.now());
    await parts.sleep(Math.min(left, interval), signal);
    signal.throwIfAborted();
    const last = parts.now() >= wait.expiresAt; // approved in its last seconds, it still counts
    const answer = await request(parts, wait.url, signal, {
      grant_type: GRANT,
      device_code: wait.deviceCode,
      client_id: CLIENT,
    }).catch(() => null); // a lost connection is asked again until the code runs out
    signal.throwIfAborted();
    if (answer?.status === 200) {
      const key = text(answer.body, 'access_token');
      if (!KEY.test(key)) throw failed(origin, 'its answer holds no usable key');
      return key;
    }
    const why = answer === null ? '' : text(answer.body, 'error');
    if (why === 'access_denied') {
      throw refuse('sign_in_denied', `The sign-in was denied at ${origin}.`);
    }
    if (why === 'slow_down' || answer?.status === 429) interval += 5_000;
    const goesOn =
      answer === null ||
      answer.status >= 500 ||
      [408, 429].includes(answer.status) ||
      ['slow_down', 'authorization_pending', 'expired_token'].includes(why);
    if (!goesOn) throw failed(origin, said(answer));
    if (last || why === 'expired_token') {
      throw refuse('sign_in_expired', 'The code ran out before anybody approved it.', 'Try again.');
    }
  }
};
