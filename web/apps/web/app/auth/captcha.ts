// Is it a person who signs in? hCaptcha is asked, before the way to GitHub begins. It keeps robots
// off and nobody else: who may come in is GitHub's word, and how often the rate limit's. So when
// hCaptcha is away, or does not take our keys, the sign-in goes on and the log says so.
import {
  isJsonObject,
  isPublicAddress,
  logger,
  readWithinLimit,
  renderThrowable,
} from '@ultimat3/core';
import type { CaptchaKeys } from '../../shared/captcha';

const API = 'https://api.hcaptcha.com';
const VERIFY_URL = `${API}/siteverify`;
/** What its own script asks first: whether it takes this site key, at this host. */
const SITE_KEY_URL = `${API}/checksiteconfig`;
const SCRIPT_URL = 'https://js.hcaptcha.com/1/api.js';

const WITHIN_MS = 5_000;
/** An answer is a few hundred bytes. */
const ANSWER_BYTES = 16 * 1024;
/**
 * A token is two to four thousand letters of base64. Another one is not passed on: what hCaptcha
 * calls a bad request counts as a mistake of ours, and lets people in.
 */
const TOKEN = /^[\w.~+/=-]{1,16384}$/;
const LOG_EVERY_MS = 60_000;

/** Its words for a mistake of ours, which every person would meet. The fifth is not in its docs. */
const OURS: ReadonlySet<unknown> = new Set([
  'missing-input-secret',
  'invalid-input-secret',
  'sitekey-secret-mismatch',
  'not-using-dummy-passcode',
  'not-using-dummy-secret',
  'missing-remoteip',
  'invalid-remoteip',
  'bad-request',
]);

type Fetch = (url: string, init: RequestInit) => Promise<Response>;

/** `away`: it did not answer, or not as itself. `ours`: it answered that something here is wrong. */
interface Excuse {
  readonly is: 'away' | 'ours';
  readonly detail: string;
}
type Verdict = { readonly is: 'good' | 'bad' } | Excuse;

/** Why there is no way on; the sign-in page has a sentence for each. */
export type NoPerson = 'check' | 'refused' | 'blocked';

export interface Captcha {
  /** `null`: go on. `sent` is what the sign-in page posted: a token, or that it got none. */
  refuses(sent: unknown, ip: string | null): Promise<NoPerson | null>;
}

export interface CaptchaOptions extends CaptchaKeys {
  /** Where the hub lives. */
  readonly host: string;
  readonly fetch: Fetch;
  readonly now?: () => number;
}

const AWAY = (detail: string): Verdict => ({ is: 'away', detail });

export function hcaptcha(options: CaptchaOptions): Captcha {
  const { siteKey, secret, host } = options;
  const now = options.now ?? Date.now;
  const quietUntil = { away: 0, ours: 0 };

  /** Never rejects, and never logs what was sent: the secret is in it. */
  const ask = async (
    url: string,
    init: RequestInit,
    read: (response: Response) => Promise<Verdict>,
  ): Promise<Verdict> => {
    try {
      const signal = AbortSignal.timeout(WITHIN_MS);
      const response = await options.fetch(url, { ...init, redirect: 'error', signal });
      if (response.status < 500) return await read(response);
      await response.body?.cancel();
      return AWAY(`${url} answered ${response.status}`);
    } catch (error) {
      return AWAY(`${url}: ${renderThrowable(error)}`);
    }
  };

  const jsonOf = async (response: Response): Promise<unknown> => {
    const read = await readWithinLimit(response.body, ANSWER_BYTES);
    return 'bytes' in read ? JSON.parse(new TextDecoder().decode(read.bytes)) : null;
  };

  const tokenIsGood = (token: string, ip: string | null): Promise<Verdict> => {
    const form = new URLSearchParams({ secret, response: token, sitekey: siteKey });
    // An address of the cluster's own says nothing about the caller.
    if (ip !== null && isPublicAddress(ip)) form.set('remoteip', ip);
    return ask(VERIFY_URL, { method: 'POST', body: form }, async (response) => {
      const body = await jsonOf(response);
      if (!isJsonObject(body) || typeof body.success !== 'boolean') {
        return AWAY(`${VERIFY_URL} answered ${response.status} with no verdict`);
      }
      if (body.success) return { is: 'good' };
      const codes: unknown = body['error-codes'];
      const mine = Array.isArray(codes) ? codes.find((code) => OURS.has(code)) : undefined;
      return mine === undefined ? { is: 'bad' } : { is: 'ours', detail: `siteverify: ${mine}` };
    });
  };

  /**
   * A browser that got no token says so, and a robot can say it too. So the hub looks for itself:
   * when hCaptcha works from here and takes the site key, it is the browser that keeps it out.
   */
  const works = async (): Promise<Verdict> => {
    const asks = `${SITE_KEY_URL}?${new URLSearchParams({ sitekey: siteKey, host })}`;
    const [script, key] = await Promise.all([
      ask(SCRIPT_URL, {}, async (response) => {
        await response.body?.cancel();
        return response.ok ? { is: 'good' } : AWAY(`${SCRIPT_URL} answered ${response.status}`);
      }),
      ask(asks, { method: 'POST' }, async (response) => {
        // A key it does not know is refused in plain words, not in JSON.
        const body: unknown = await jsonOf(response).catch(() => null);
        return isJsonObject(body) && body.pass === true
          ? { is: 'good' }
          : { is: 'ours', detail: `HCAPTCHA_SITE_KEY is not taken at ${host}` };
      }),
    ]);
    return key.is === 'good' ? script : key;
  };

  /** Once a minute at most: while it lasts, every sign-in meets the same. */
  const goOn = ({ is, detail }: Excuse): null => {
    if (now() < quietUntil[is]) return null;
    quietUntil[is] = now() + LOG_EVERY_MS;
    if (is === 'ours') logger.error('hub.captcha.keys_refused', { detail });
    else logger.warn('hub.captcha.away', { detail });
    return null;
  };

  return {
    async refuses(sent, ip) {
      const { token, failed } = isJsonObject(sent) ? sent : {};
      if (typeof token === 'string' && token !== '') {
        if (!TOKEN.test(token)) return 'refused';
        const verdict = await tokenIsGood(token, ip);
        if ('detail' in verdict) return goOn(verdict);
        return verdict.is === 'good' ? null : 'refused';
      }
      if (failed !== true) return 'check';
      const verdict = await works();
      return 'detail' in verdict ? goOn(verdict) : 'blocked';
    },
  };
}
