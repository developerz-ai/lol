// The app's plain routes behind the framework's real request pipeline: the session's cookie, rate
// limits, CSRF, headers and what stands in front of them all.
import {
  defineHttpConfig,
  httpPipeline,
  httpRouter,
  type Middleware,
  type Route,
} from '@ultimat3/http';
import { appAuth } from '../app/auth/auth';
import { sessionAuthenticator } from '../app/auth/authenticator';

export const ORIGIN = 'http://localhost:4300';
/** Where every request here comes from. */
export const CLIENT_IP = '203.0.113.7';

export function send(
  routes: readonly Route[],
  options: { readonly middleware?: readonly Middleware[] } = {},
) {
  const pipeline = httpPipeline({
    table: httpRouter(routes),
    config: defineHttpConfig({ rateLimit: { scope: 'process' } }),
    ...(options.middleware === undefined ? {} : { middleware: options.middleware }),
    hooks: { authenticate: sessionAuthenticator(appAuth) },
  });
  return (path: string, init: RequestInit = {}): Promise<Response> =>
    pipeline.handle(new Request(new URL(path, ORIGIN), { redirect: 'manual', ...init }), {
      role: 'web',
      ip: CLIENT_IP,
    });
}

/** What a browser would send back of the cookies in `response`: the ones not being cleared. */
export const cookiesOf = (response: Response): string =>
  response.headers
    .getSetCookie()
    .filter((line) => !/max-age=0/i.test(line))
    .map((line) => line.split(';')[0] ?? '')
    .join('; ');
