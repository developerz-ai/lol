// Every action of this app, registered in one call. From this list the framework makes the HTTP
// routes, `openapi.json` and the typed client the deck calls (`shared/browser-client.ts`).
import { defineApi } from '@ultimat3/action';
import * as auth from '../app/auth/actions';
import * as push from '../app/push/actions';
import * as relays from '../app/relays/actions';
import * as health from './health';

export const api = defineApi({
  actions: [
    // One entry per line: branches that each add one merge cleanly (x merge-driver).
    auth,
    health,
    push,
    relays,
  ],
  queries: [],
  jobs: [],
  tasks: [],
});

/** What the typed client is shaped from — imported as a TYPE only by `shared/browser-client.ts`. */
export type Api = typeof api;
