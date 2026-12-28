// The policy (CSP) of the sign-in page while it asks whether somebody is a person. It alone names
// hCaptcha's hosts: a frame whose page is a `data:` address has the policy of the page around it.
//
// Ultimate writes one policy on every answer and lets a page only add a second, narrower one (`As of
// 33.4`), and a host that stood in the one policy would stand on the deck too. So this one answer
// changes what is written on it. Should the framework write it some other way one day, the page
// keeps the narrow policy and the test beside this file says so.
import { cspHashSource, type Middleware } from '@ultimat3/http';
import { CHECK_SCRIPT } from '../../shared/captcha';
import { SIGN_IN_PATH } from './settings';

const HCAPTCHA = ['https://hcaptcha.com', 'https://*.hcaptcha.com'];

const WIDER: ReadonlyMap<string, readonly string[]> = new Map([
  ['script-src', [cspHashSource(CHECK_SCRIPT), ...HCAPTCHA]],
  ['style-src', HCAPTCHA],
  ['connect-src', HCAPTCHA],
  ['frame-src', ['data:', ...HCAPTCHA]],
]);

/** `policy` with the check in it. It has no `frame-src` of its own: nothing else is ever framed. */
export function withCheck(policy: string): string {
  const directives = new Map(
    policy.split('; ').map((directive) => {
      const [name = '', ...sources] = directive.split(' ');
      return [name, sources] as const;
    }),
  );
  for (const [name, more] of WIDER)
    directives.set(name, [...(directives.get(name) ?? []), ...more]);
  return [...directives].map(([name, sources]) => [name, ...sources].join(' ')).join('; ');
}

const isPolicy = (header: string): boolean =>
  header === 'content-security-policy' || header === 'content-security-policy-report-only';

/** Only where somebody is asked: without hCaptcha's keys it is not there at all (`runtime.ts`). */
export const signInPolicy: Middleware = async (request, ctx, next) => {
  const page = await next(request, ctx);
  if (ctx.route?.path !== SIGN_IN_PATH) return page;
  const answer = new Response(page.body, page);
  const set = answer.headers.set.bind(answer.headers);
  answer.headers.set = (name, value) => set(name, isPolicy(name) ? withCheck(value) : value);
  return answer;
};
