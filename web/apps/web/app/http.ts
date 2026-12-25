// What this app says about HTTP. Module scope is the wiring: the boot imports this before it listens.
import { configureHttp } from '@ultimat3/http';
import { isDevelopment } from './origin';

/**
 * A relay can be anywhere, so the page may open a socket or a request to any host, over TLS only.
 * Everything else keeps the framework's own tight policy. Pictures: GitHub's, of people.
 */
export const cspExtend = (development: boolean): Readonly<Record<string, readonly string[]>> => ({
  'connect-src': [
    'https:',
    'wss:',
    ...(development ? ['ws://localhost:*', 'http://localhost:*'] : []),
  ],
  'img-src': ['https://avatars.githubusercontent.com'],
});

configureHttp({
  // No other site may call this one with its visitors' cookies.
  cors: { origins: [] },
  // Nothing sent here is longer than a push message or a list of ids.
  bodyLimitBytes: 64 * 1024,
  requestTimeoutMs: 30_000,
  security: { csp: { extend: cspExtend(isDevelopment()) } },
});
