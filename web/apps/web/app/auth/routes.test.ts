// Signing in and out through the real pipeline and a real database, against the GitHub of `x dev`.
import { apiRoutes } from '@ultimat3/cli';
import { db, sql } from '@ultimat3/db';
import type { Route } from '@ultimat3/http';
import { expect, unitTest } from '@ultimat3/testing';
import { api } from '../../api';
import { devGithubFetch, devGithubRoute } from '../../dev/github';
import { whoIn } from '../../shared/who-is-here';
import { useDatabase } from '../../test/database';
import { cookiesOf, ORIGIN, send } from '../../test/pipeline';
import { frontDoor } from '../pwa/front-door';
import { appAuth } from './auth';
import { githubProvider } from './github';
import { signInRoutes } from './routes';

useDatabase();

interface GithubUser {
  readonly id: number;
  readonly login: string;
}

function hub(user?: GithubUser | (() => Response), auth: typeof appAuth = appAuth) {
  const routes = signInRoutes({
    auth,
    baseUrl: ORIGIN,
    secret: () => 'a-secret-for-tests-of-at-least-32-bytes',
    provider: () =>
      githubProvider({
        credentials: () => ({ clientId: 'dev', clientSecret: 'dev' }),
        authorizeUrl: `${ORIGIN}${devGithubRoute.path}`,
        fetch: async (url, init) => {
          if (user === undefined || !url.endsWith('/user')) return await devGithubFetch(url, init);
          return typeof user === 'function' ? user() : Response.json(user);
        },
      }),
  });
  const page: Route = {
    method: 'GET',
    path: '/sign-in',
    meta: { name: 'sign-in', auth: 'public' },
    handler: () => new Response('the page'),
  };
  return send([...routes, ...apiRoutes(), devGithubRoute, page], {
    middleware: [frontDoor(() => appAuth().sessions.policy.cookieName)],
  });
}

const at = (response: Response): string => response.headers.get('location') ?? '';

/** To GitHub and back, as a browser goes: the last answer, and the cookies it leaves. */
async function signIn(request: ReturnType<typeof hub>, held = '') {
  const start = await request('/auth/sso/github', { headers: { cookie: held } });
  const cookie = [cookiesOf(start), held].filter((each) => each !== '').join('; ');
  const github = await request(at(start));
  const back = await request(at(github), { headers: { cookie } });
  return { back, callback: at(github), cookie, session: cookiesOf(back) };
}

const count = async (table: 'x_sessions' | 'x_users' | 'people'): Promise<number> => {
  const row = await db().one<{ n: number }>(
    table === 'people'
      ? sql`select count(*)::int as n from people`
      : table === 'x_users'
        ? sql`select count(*)::int as n from x_users`
        : sql`select count(*)::int as n from x_sessions`,
  );
  return row?.n ?? -1;
};

unitTest('who says no at GitHub lands on a page, not on JSON', async () => {
  const request = hub();
  const start = await request('/auth/sso/github');
  const state = new URL(at(start)).searchParams.get('state') ?? '';
  const back = await request(`/auth/sso/github/callback?error=access_denied&state=${state}`, {
    headers: { cookie: cookiesOf(start) },
  });
  expect(back.status).toBe(303);
  expect(at(back)).toBe('/sign-in?why=cancelled');
  expect(cookiesOf(back)).toBe('');
});

unitTest('a callback nobody started, or used twice, signs nobody in', async () => {
  const request = hub({ id: 11, login: 'twice' });
  const forged = await request('/auth/sso/github/callback?code=dev&state=forged');
  expect(at(forged)).toBe('/sign-in?why=again');
  const { callback, cookie } = await signIn(request);
  const again = await request(callback, { headers: { cookie } });
  expect(at(again)).toBe('/sign-in?why=again');
  expect(cookiesOf(again)).toBe('');
});

unitTest('GitHub being down is said as that', async () => {
  const { back } = await signIn(hub(() => new Response('<html>', { status: 503 })));
  expect(at(back)).toBe('/sign-in?why=github');
  const nameless = await signIn(hub(() => Response.json({ id: 12 })));
  expect(at(nameless.back)).toBe('/sign-in?why=github');
});

unitTest('a sign-in ends on the deck with a session no cache keeps', async () => {
  const { back, session } = await signIn(hub({ id: 1815, login: 'ada' }));
  expect(back.status).toBe(303);
  expect(at(back)).toBe('/deck');
  expect(back.headers.get('cache-control')).toContain('no-store');
  expect(session).toStartWith('__Host-x_session=');
  // So the page knows whose copy it may draw, before it asks anybody.
  expect(whoIn(session)).toBe('gh:1815');
});

unitTest('a renamed login is the same person, with its new name', async () => {
  const people = await count('people');
  await signIn(hub({ id: 42, login: 'before' }));
  await signIn(hub({ id: 42, login: 'after' }));
  expect(await count('people')).toBe(people + 1);
  const row = await db().one<{ login: string }>(
    sql`select login from people where github_id = '42'`,
  );
  expect(row?.login).toBe('after');
});

unitTest('a login that changed hands is another person', async () => {
  const users = await count('x_users');
  await signIn(hub({ id: 100, login: 'taken' }));
  await signIn(hub({ id: 101, login: 'taken' }));
  expect(await count('x_users')).toBe(users + 2);
});

unitTest('no mail address reaches the database', async () => {
  await signIn(hub({ id: 55, login: 'private' }));
  const rows = await db().query<{ email: string }>(
    sql`select email from x_users where email not like 'gh-%@github.invalid'`,
  );
  expect(rows).toEqual([]);
});

unitTest('signing out ends the session, empties the device and may be done twice', async () => {
  const request = hub({ id: 77, login: 'leaver' });
  const { session } = await signIn(request);
  const before = await count('x_sessions');
  const post = { method: 'POST', headers: { cookie: session, origin: ORIGIN } };
  const out = await request('/auth/sign-out', post);
  expect(out.status).toBe(303);
  expect(at(out)).toBe('/');
  expect(out.headers.get('clear-site-data')).toBe('"cache", "storage"');
  expect(cookiesOf(out)).toBe('');
  expect(await count('x_sessions')).toBe(before - 1);
  expect((await request('/auth/sign-out', post)).status).toBe(303);
});

unitTest('another site cannot sign somebody out', async () => {
  const request = hub({ id: 78, login: 'stays' });
  const { session } = await signIn(request);
  const before = await count('x_sessions');
  const forged = await request('/auth/sign-out', {
    method: 'POST',
    headers: { cookie: session, origin: 'https://evil.example.com' },
  });
  expect(forged.status).toBe(403);
  expect(await count('x_sessions')).toBe(before);
});

unitTest('a sign-in clears away sessions nobody used for 90 days, and only those', async () => {
  await signIn(hub({ id: 90, login: 'gone' }));
  await signIn(hub({ id: 91, login: 'here' }));
  await db().execute(sql`
    update x_sessions set last_seen_at = last_seen_at - interval '91 days'
    where user_id = (select id from x_users where external_id = 'gh:90')`);
  await signIn(hub({ id: 92, login: 'next' }));
  const left = await db().query<{ external_id: string }>(sql`
    select u.external_id from x_sessions s join x_users u on u.id = s.user_id
    where u.external_id in ('gh:90', 'gh:91') order by 1`);
  expect(left).toEqual([{ external_id: 'gh:91' }]);
});

/** Calls an action as the deck's script does. */
const call = (request: ReturnType<typeof hub>, action: { path: string }, session: string) =>
  request(action.path, {
    method: 'POST',
    headers: { cookie: session, origin: ORIGIN, 'content-type': 'application/json' },
    body: '{}',
  });

unitTest('opening the deck hands the cookie back with its time full again', async () => {
  const request = hub({ id: 120, login: 'daily' });
  const { session } = await signIn(request);
  const answer = await call(request, api.actions.deckStart.describe(), session);
  expect(answer.status).toBe(200);
  expect(cookiesOf(answer)).toBe(session);
  expect(answer.headers.getSetCookie()[0]).toContain('Max-Age=34560000');
  expect(whoIn(cookiesOf(answer))).toBe('gh:120');
});

unitTest('deleting the account signs this browser out and every other one of it', async () => {
  const request = hub({ id: 121, login: 'leaves' });
  const here = await signIn(request);
  const there = await signIn(request);
  const answer = await call(request, api.actions.accountDelete.describe(), here.session);
  expect(answer.status).toBe(200);
  expect(cookiesOf(answer)).toBe('');
  expect(answer.headers.getSetCookie().map((line) => line.split('=')[0])).toEqual([
    '__Host-lol_who',
    '__Host-x_session',
  ]);
  // Drafts and the kept list are not there for the next person at this device.
  expect(answer.headers.get('clear-site-data')).toBe('"cache", "storage"');
  const after = await call(request, api.actions.deckStart.describe(), there.session);
  expect(after.status).toBe(401);
});

unitTest('the button on the page works without a script too', async () => {
  const request = hub({ id: 122, login: 'form' });
  const { session } = await signIn(request);
  const answer = await request(api.actions.accountDelete.describe().path, {
    method: 'POST',
    headers: {
      cookie: session,
      origin: ORIGIN,
      accept: 'text/html',
      'content-type': 'application/x-www-form-urlencoded',
    },
  });
  expect(answer.status).toBe(303);
  expect(new URL(at(answer), ORIGIN).pathname).toBe('/');
});

unitTest('a cleaning up that fails costs nobody their sign-in', async () => {
  const down = {
    now(): never {
      throw new TypeError('the sweep fails');
    },
  };
  // Asked for at the start, at the callback, for the other session, and then for the sweep.
  let asked = 0;
  const flaky = () => {
    asked += 1;
    return asked < 4 ? appAuth() : { ...appAuth(), clock: down as never };
  };
  const { back } = await signIn(hub({ id: 123, login: 'lucky' }, flaky));
  expect(at(back)).toBe('/deck');
  expect(asked).toBe(4);
});

unitTest(
  'another person signing in on the device ends the session of the first there',
  async () => {
    const ada = await signIn(hub({ id: 130, login: 'first' }));
    const elsewhere = await signIn(hub({ id: 130, login: 'first' }));
    const bob = await signIn(hub({ id: 131, login: 'second' }), ada.session);
    expect(whoIn(bob.session)).toBe('gh:131');
    const request = hub();
    const status = async (session: string): Promise<number> =>
      (await call(request, api.actions.deckStart.describe(), session)).status;
    expect(await status(ada.session)).toBe(401);
    expect(await status(elsewhere.session)).toBe(200);
    expect(await status(bob.session)).toBe(200);
  },
);

unitTest(
  'signing in again as oneself ends nothing: messages hang on the older session',
  async () => {
    const request = hub({ id: 132, login: 'again' });
    const before = await signIn(request);
    await signIn(request, before.session);
    const answer = await call(request, api.actions.deckStart.describe(), before.session);
    expect(answer.status).toBe(200);
  },
);

unitTest('the sign-in page takes away the name of somebody whose session ran out', async () => {
  const request = hub({ id: 133, login: 'late' });
  const { session } = await signIn(request);
  await db().execute(sql`
    update x_sessions set last_seen_at = last_seen_at - interval '91 days'
    where user_id = (select id from x_users where external_id = 'gh:133')`);
  const page = await request('/sign-in', { headers: { cookie: session } });
  expect(await page.text()).toBe('the page');
  expect(page.headers.getSetCookie().map((line) => line.split('=')[0])).toEqual([
    '__Host-lol_who',
    '__Host-x_session',
  ]);
  expect(cookiesOf(page)).toBe('');
  // Nothing else goes: whoever comes back finds the draft.
  expect(page.headers.get('clear-site-data')).toBeNull();
});

unitTest('somebody who is in goes on to the deck, but reads a refusal first', async () => {
  const request = hub({ id: 134, login: 'in' });
  const headers = { cookie: (await signIn(request)).session };
  expect(at(await request('/sign-in', { headers }))).toBe('/deck');
  const refused = await request('/sign-in?why=cancelled', { headers });
  expect(await refused.text()).toBe('the page');
  expect(refused.headers.getSetCookie()).toEqual([]);
});
