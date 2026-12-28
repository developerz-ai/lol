// hCaptcha's hosts stand in the policy of one page and of no other, on the answer a browser gets.
import {
  cspHashSource,
  defineHttpConfig,
  httpPipeline,
  httpRouter,
  type Route,
} from '@ultimat3/http';
import { expect, unitTest } from '@ultimat3/testing';
import { CHECK_SCRIPT } from '../../shared/captcha';
import { useDatabase } from '../../test/database';
import { ORIGIN } from '../../test/pipeline';
import { frontDoor } from '../pwa/front-door';
import { signInPolicy } from './sign-in-policy';

useDatabase();

const page = (path: string): Route => ({
  method: 'GET',
  path,
  meta: { name: path, auth: 'public' },
  handler: () => new Response('<h1>a page</h1>', { headers: { 'content-type': 'text/html' } }),
});

/** As it stands in front of the pages (`runtime.ts`), deployed or under `x dev`. */
const hub = (asks: boolean, dev = false) => {
  const pipeline = httpPipeline({
    table: httpRouter(['/', '/sign-in', '/deck'].map(page)),
    config: defineHttpConfig({ dev, rateLimit: { scope: 'process' } }),
    middleware: [...(asks ? [signInPolicy] : []), frontDoor(() => 'session')],
  });
  return (path: string): Promise<Response> =>
    pipeline.handle(new Request(new URL(path, ORIGIN)), { role: 'web', ip: '203.0.113.7' });
};

const NAME = 'content-security-policy';

const policyOf = (answer: Response, name = NAME): ReadonlyMap<string, readonly string[]> => {
  const policy = answer.headers.get(name) ?? '';
  // Two policies would be joined by a comma, and the narrower would win.
  expect(policy).not.toContain(',');
  return new Map(policy.split('; ').map((each) => [each.split(' ')[0] ?? '', each.split(' ')]));
};

const HOSTS = ['https://hcaptcha.com', 'https://*.hcaptcha.com'];

unitTest('the sign-in page may show the check, and stays as narrow as it was else', async () => {
  const was = policyOf(await hub(false)('/sign-in'));
  const is = policyOf(await hub(true)('/sign-in'));
  const wider = ['script-src', 'style-src', 'connect-src', 'frame-src'];
  for (const directive of wider) {
    expect(is.get(directive)).toEqual(expect.arrayContaining(HOSTS));
    expect(is.get(directive)).toEqual(expect.arrayContaining([...(was.get(directive) ?? [])]));
  }
  expect(is.get('script-src')).toContain(cspHashSource(CHECK_SCRIPT));
  expect(is.get('script-src')).not.toContain('data:');
  expect(is.get('frame-src')).toContain('data:');
  const others = [...was.keys()].filter((name) => !wider.includes(name));
  expect(others).toContain('frame-ancestors');
  for (const name of others) expect(is.get(name)).toEqual(was.get(name));
});

unitTest(
  'no other page names hCaptcha, keys or not; without keys the sign-in page neither',
  async () => {
    const [off, on] = [hub(false), hub(true)];
    for (const [ask, path] of [
      [on, '/'],
      [on, '/deck'],
      [on, '/nowhere'],
      [off, '/'],
      [off, '/deck'],
      [off, '/nowhere'],
      [off, '/sign-in'],
    ] as const) {
      const policy = (await ask(path)).headers.get(NAME);
      expect(policy).toContain("default-src 'self'");
      expect(policy).not.toContain('hcaptcha');
    }
  },
);

unitTest('where the policy is only reported, it is the same one', async () => {
  const answer = await hub(true, true)('/sign-in');
  expect(answer.headers.get(NAME)).toBeNull();
  expect(policyOf(answer, `${NAME}-report-only`).get('frame-src')).toContain('data:');
});

unitTest('the rest of the sign-in page’s answer is untouched', async () => {
  const answer = await hub(true)('/sign-in');
  expect(answer.status).toBe(200);
  expect(await answer.text()).toBe('<h1>a page</h1>');
  expect(answer.headers.get('content-type')).toBe('text/html');
  expect(answer.headers.get('x-content-type-options')).toBe('nosniff');
  // What the front door says goes along.
  expect(answer.headers.getSetCookie()).toHaveLength(1);
});
