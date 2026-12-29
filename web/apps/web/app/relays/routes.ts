// The installer of a relay, and the short form of a join link. The same for everybody, so requests
// are counted in this process: a row in Postgres for each would cost more than the answer.
import { join } from 'node:path';
import { type Route, redirect } from '@ultimat3/http';
import { DECK_PATH } from '../auth/settings';

/** Seat of the script: the relay's own package. The image carries it at the same place. */
export const RELAY_SCRIPT = join(import.meta.dir, '../../../../packages/relay/relay.sh');

/** `curl -fsSL https://lol.developerz.ai/relay.sh | sh` */
export const relayScriptRoute: Route = {
  method: 'GET',
  path: '/relay.sh',
  meta: { name: 'relay.script', auth: 'public', rateLimitScope: 'process' },
  handler: async () =>
    new Response(await Bun.file(RELAY_SCRIPT).text(), {
      headers: {
        'content-type': 'text/plain; charset=utf-8',
        'cache-control': 'public, max-age=300',
      },
    }),
};

/** A browser carries the fragment over a redirect, and shows it to no server on the way. */
export const joinRoute: Route = {
  method: 'GET',
  path: '/join',
  meta: { name: 'relay.join', auth: 'public', rateLimitScope: 'process' },
  handler: () => redirect(DECK_PATH),
};
