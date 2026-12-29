// The public halves of the hub's keys, for every relay anywhere.
import type { Route } from '@ultimat3/http';
import { hubKeys } from './hub-keys';

/** Long enough that a relay asks rarely, short enough that a new key is known before it signs. */
const KEEP_S = 300;

export const jwksRoute: Route = {
  method: 'GET',
  path: '/.well-known/jwks.json',
  meta: {
    name: 'keys.jwks',
    auth: 'public',
    cache: { mode: 'public', maxAgeSeconds: KEEP_S },
    // Answered from memory, so counted there: a row in Postgres would cost more than the answer.
    rateLimitScope: 'process',
  },
  async handler() {
    const { all } = await hubKeys();
    return Response.json(
      { keys: all.map(({ jwk }) => jwk) },
      {
        headers: {
          'access-control-allow-origin': '*',
          'cache-control': `public, max-age=${KEEP_S}`,
        },
      },
    );
  },
};
