/**
 * What an island asks this hub: `browserClient.deckStart({})`. Every action this app registers is a
 * method here, typed from its own schemas. The imports of types leave no trace in the script, so
 * `site/` islands may use it too (`site/` may not import `app/`).
 *
 * The framework's `rpc` does the same and weighs 9 kB more in what somebody waits for: titles of
 * errors that only a server has, streams, build ids. The request is the framework's own transport,
 * at the path the framework derives, so nothing here has to be kept in step with it.
 */
import type { Client } from '@ultimat3/action';
import { actionPath, clientTransport, problemOf, UltimateError } from '@ultimat3/core/page';
import type { Api } from '../api';

/** `undefined` for an answer that is not the hub's, a proxy's page: the transport has its words. */
const refusalOf = (answer: string): UltimateError | undefined => {
  const { code, cause, detail } = problemOf(answer);
  if (typeof code !== 'string') return undefined;
  const said = [cause, detail].find((each) => typeof each === 'string');
  return new UltimateError({
    code,
    cause: said ?? `the hub refused with ${code}`,
    fix: `bunx x errors explain ${code}`,
  });
};

const post = (name: string, input: unknown): Promise<unknown> =>
  clientTransport({
    method: 'POST',
    url: actionPath(name),
    body: input,
    decodeError: (_, answer) => refusalOf(answer),
  });

export const browserClient = new Proxy(
  {},
  {
    // Awaited by mistake it would look like a promise, and ask for an action called "then".
    get: (_, name) =>
      typeof name === 'string' && name !== 'then'
        ? (input: unknown) => post(name, input)
        : undefined,
  },
) as Client<Api['actions']>;
