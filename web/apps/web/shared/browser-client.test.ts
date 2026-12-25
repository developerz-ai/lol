// The island's typed client reaches the server the way the server serves it: an action is a POST to
// its derived path on the page's own origin. Asserted on the wire, the one place a renamed action
// or a moved origin would show.
import { expect, unitTest } from '@ultimat3/testing';
import { browserClient } from './browser-client';

interface Sent {
  readonly method: string | undefined;
  readonly url: string;
}

/** Runs `call` against a `fetch` that records each request and answers with `respond()`. */
async function recording<T>(
  respond: () => Response,
  call: () => Promise<T>,
): Promise<{ readonly answer: T; readonly requests: readonly Sent[] }> {
  const requests: Sent[] = [];
  const real = globalThis.fetch;
  globalThis.fetch = (async (url: string, init?: RequestInit) => {
    requests.push({ method: init?.method, url });
    return respond();
  }) as typeof fetch;
  try {
    return { answer: await call(), requests };
  } finally {
    globalThis.fetch = real;
  }
}

unitTest('browserClient posts an action to its derived path on the page origin', async () => {
  const seen = await recording(
    () => Response.json({ ok: true, role: 'web' }),
    () => browserClient.health({}),
  );
  expect(seen.answer).toEqual({ ok: true, role: 'web' });
  expect(seen.requests).toEqual([{ method: 'POST', url: '/api/healths/invoke' }]);
});

unitTest(
  'a refusal carries the code of the hub, and a proxy’s page is not taken for one',
  async () => {
    const refused = async (
      body: string,
    ): Promise<{ readonly code?: string; readonly cause?: unknown }> => {
      const seen = await recording(
        () => new Response(body, { status: 401 }),
        () =>
          browserClient.health({}).then(
            () => ({}),
            (error: unknown) => error as object,
          ),
      );
      return seen.answer;
    };
    const said = JSON.stringify({ code: 'X_LOL_ACCOUNT_GONE', cause: 'It was deleted.' });
    expect(await refused(said)).toMatchObject({ code: 'X_LOL_ACCOUNT_GONE' });
    expect(String((await refused(said)).cause)).toContain('It was deleted.');
    expect((await refused('<h1>502</h1>')).code).toBe('X_CLIENT_TRANSPORT_FAILED');
  },
);

unitTest('it is no promise: awaited it asks for nothing', async () => {
  const seen = await recording(
    () => Response.json({}),
    async () => (await browserClient) === browserClient,
  );
  expect(seen).toEqual({ answer: true, requests: [] });
});
