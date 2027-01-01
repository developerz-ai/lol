// Signing in and out through the real pipeline and a real database, against the GitHub of `x dev`.
import { apiRoutes } from '@ultimat3/cli';
import { db, sql } from '@ultimat3/db';
import type { Middleware, Route } from '@ultimat3/http';
import { expect, unitTest } from '@ultimat3/testing';
import { api } from '../../api';
import { devGithubFetch, devGithubRoute } from '../../dev/github';
import { whoIn } from '../../shared/who-is-here';
import { useDatabase } from '../../test/database';
import { CLIENT_IP, cookiesOf, ORIGIN, send } from '../../test/pipeline';
import { frontDoor } from '../pwa/front-door';
import { appAuth } from './auth';
import { type Captcha, hcaptcha } from './captcha';
import { githubProvider } from './github';
import { signInRoutes } from './routes';
import { CALLBACK_PATH } from './settings';

useDatabase();

interface GithubUser {
  readonly id: number;
  readonly login: string;
}

function hub(
  user?: GithubUser | (() => Response),
  auth: typeof appAuth = appAuth,
  captcha?: Captcha,
  inFront: readonly Middleware[] = [],
) {
  const routes = signInRoutes({
    auth,
    captcha,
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
    middleware: [...inFront, frontDoor(() => appAuth().sessions.policy.cookieName)],
  });
}

const at = (response: Response): string => response.headers.get('location') ?? '';

/** To GitHub and back, as a browser goes: the last answer, and the cookies it leaves. */
async function signIn(request: ReturnType<typeof hub>, held = '', browser = {}) {
  const start = await request('/auth/sso/github', { headers: { cookie: held } });
  const cookie = [cookiesOf(start), held].filter((each) => each !== '').join('; ');
  const github = await request(at(start));
  const back = await request(at(github), { headers: { ...browser, cookie } });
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

unitTest('nor does the address or the browser somebody signs in from', async () => {
  const known: unknown[] = [];
  const look: Middleware = (request, ctx, next) => {
    if (request.pathname === CALLBACK_PATH) known.push([ctx.ip, request.header('user-agent')]);
    return next(request, ctx);
  };
  const browser = 'a browser that says who it is';
  const request = hub({ id: 56, login: 'unmarked' }, appAuth, undefined, [look]);
  await signIn(request, '', { 'user-agent': browser });
  // The hub knew both: else the empty row would prove nothing.
  expect(known).toEqual([[CLIENT_IP, browser]]);
  const rows = await db().query(sql`
    select s.ip, s.user_agent from x_sessions s join x_users u on u.id = s.user_id
    where u.external_id = 'gh:56'`);
  expect(rows).toEqual([{ ip: null, user_agent: null }]);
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

unitTest('a session from before loses its address and browser at the next request', async () => {
  const request = hub({ id: 57, login: 'before' });
  const { session } = await signIn(request);
  // Two days on, so that this request also writes when the session was last used.
  await db().execute(sql`
    update x_sessions set ip = '203.0.113.7', user_agent = 'an old browser',
      last_seen_at = last_seen_at - interval '2 days'
    where user_id = (select id from x_users where external_id = 'gh:57')`);
  for (const _ of ['clears it', 'is still in']) {
    const answer = await call(request, api.actions.deckStart.describe(), session);
    expect(answer.status).toBe(200);
    const rows = await db().query(sql`
      select s.ip, s.user_agent, s.last_seen_at > now() - interval '1 day' as used
      from x_sessions s join x_users u on u.id = s.user_id where u.external_id = 'gh:57'`);
    expect(rows).toEqual([{ ip: null, user_agent: null, used: true }]);
  }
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

unitTest('a lost phone is signed out from any other device, which stays in', async () => {
  const request = hub({ id: 124, login: 'loses' });
  const other = await signIn(hub({ id: 125, login: 'other' }));
  const [here, phone, laptop] = [
    await signIn(request),
    await signIn(request),
    await signIn(request),
  ];
  const end = api.actions.sessionsEnd.describe();
  expect((await call(request, end, '')).status).toBe(401);
  const answer = await call(request, end, here.session);
  expect(answer.status).toBe(200);
  // This browser keeps its session and what the deck has kept in it.
  expect(answer.headers.getSetCookie()).toEqual([]);
  expect(answer.headers.get('clear-site-data')).toBeNull();
  const status = async ({ session }: { readonly session: string }): Promise<number> =>
    (await call(request, api.actions.deckStart.describe(), session)).status;
  expect(await Promise.all([here, phone, laptop, other].map(status))).toEqual([200, 401, 401, 200]);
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

/** hCaptcha, made up: it takes a token once, and is there or not. */
function checking(there = true): Captcha {
  const fresh = new Set(['P1_good', 'P1_other']);
  return hcaptcha({
    siteKey: 'site-key',
    secret: 'a-word-for-nobody',
    host: 'hub.example.com',
    async fetch(url, init) {
      if (!there) throw new TypeError('Unable to connect');
      if (!url.endsWith('/siteverify')) return Response.json({ pass: true });
      const token = new URLSearchParams(String(init.body)).get('response') ?? '';
      if (fresh.delete(token)) return Response.json({ success: true });
      return Response.json({ success: false, 'error-codes': ['already-seen-response'] });
    },
  });
}

/** The page's script, with what it got from the check. */
const post = (request: ReturnType<typeof hub>, sent: unknown): Promise<Response> =>
  request('/auth/sso/github', {
    method: 'POST',
    headers: { origin: ORIGIN, 'content-type': 'application/json' },
    body: JSON.stringify(sent),
  });
const toOf = async (response: Response): Promise<string> => (await response.json()).to;

unitTest(
  'with a check, a sign-in goes to GitHub with a token that passes, and all the way',
  async () => {
    const request = hub({ id: 140, login: 'person' }, appAuth, checking());
    const start = await post(request, { token: 'P1_good' });
    expect(start.status).toBe(200);
    expect(start.headers.get('cache-control')).toContain('no-store');
    expect(start.headers.get('location')).toBeNull();
    const github = await request(await toOf(start));
    // The way back is asked nothing: what it carries was sealed at the start.
    const back = await request(at(github), { headers: { cookie: cookiesOf(start) } });
    expect(at(back)).toBe('/deck');
    expect(whoIn(cookiesOf(back))).toBe('gh:140');
  },
);

unitTest(
  'a start without a token that passes ends on the page, which says what to do',
  async () => {
    const request = hub({ id: 141, login: 'robot' }, appAuth, checking());
    // The button of the home page, an old bookmark, a page without a script.
    const link = await request('/auth/sso/github');
    expect([link.status, at(link)]).toEqual([303, '/sign-in?why=check']);
    expect(cookiesOf(link)).toBe('');
    await post(request, { token: 'P1_good' });
    for (const [sent, why] of [
      [{}, 'check'],
      [{ token: 'P1_good' }, 'refused'],
      [{ token: 'made up' }, 'refused'],
      [{ failed: true }, 'blocked'],
    ] as const) {
      const answer = await post(request, sent);
      expect(await toOf(answer)).toBe(`/sign-in?why=${why}`);
      // Nothing to come back with.
      expect(cookiesOf(answer)).toBe('');
    }
  },
);

unitTest('none of these answers leads around in a circle', async () => {
  const request = hub({ id: 142, login: 'round' }, appAuth, checking());
  for (const why of ['check', 'refused', 'blocked']) {
    const page = await request(`/sign-in?why=${why}`);
    expect([page.status, await page.text()]).toEqual([200, 'the page']);
  }
});

unitTest('hCaptcha being away stops nobody at the page, with a token or without', async () => {
  const request = hub({ id: 143, login: 'patient' }, appAuth, checking(false));
  for (const sent of [{ token: 'P1_good' }, { failed: true }]) {
    expect(await toOf(await post(request, sent))).toStartWith(`${ORIGIN}${devGithubRoute.path}`);
  }
  // It is not asked about a link, so that one leads to the page all the same.
  expect(at(await request('/auth/sso/github'))).toBe('/sign-in?why=check');
});

unitTest(
  'without a check the link leads to GitHub at once, and nothing takes a token',
  async () => {
    const request = hub({ id: 144, login: 'own' });
    const start = await request('/auth/sso/github');
    expect(start.status).toBe(302);
    expect(at(start)).toStartWith(`${ORIGIN}${devGithubRoute.path}`);
    expect((await post(request, { token: 'P1_good' })).status).toBe(405);
  },
);

unitTest('another site cannot begin a sign-in with a token of its own', async () => {
  const request = hub({ id: 145, login: 'forged' }, appAuth, checking());
  const forged = await request('/auth/sso/github', {
    method: 'POST',
    headers: { origin: 'https://evil.example.com', 'content-type': 'application/json' },
    body: '{"token":"P1_good"}',
  });
  expect(forged.status).toBe(403);
});
