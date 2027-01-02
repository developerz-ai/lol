// Answers the framework gives one way and this app needs another, each at the last moment
// before it leaves. Ultimate has no setting for them (`As of 33.4`): a route cannot name its
// worker strategy or a tag of its own for the head, a manifest cannot name its start page, an icon
// of its own or what a second launch does. What it can name is in `app.config.ts`.
import { clearSessionCookie, readSessionCookie } from '@ultimat3/auth';
import { isAnonymous } from '@ultimat3/core';
import type { Middleware, RequestContext, UltimateRequest } from '@ultimat3/http';
import { asset } from '@ultimat3/render';
import { appAuth } from '../auth/auth';
import { nobodyCookie } from '../auth/cookie';
import { DECK_PATH, SIGN_IN_PATH } from '../auth/settings';
import { withPlays } from '../deck/files/look/play/worker';
import { WorkerRuleError } from './errors';
import { withPeople } from './worker';

const DECK_RULE = '{"p":"^/deck/?$","s":"networkFirst","c":"precache"}';

/**
 * The deck's page is the same for everybody and changes only with a release, so the kept copy
 * answers at once, on any network. A new release is picked up by its new worker, on the next open.
 */
export function deckFirst(worker: string): string {
  if (!worker.includes(DECK_RULE)) throw new WorkerRuleError();
  return worker.replace(DECK_RULE, DECK_RULE.replace('networkFirst', 'cacheFirst'));
}

/**
 * The framework shrinks one square to every icon. A launcher that cuts a circle wants the ground up
 * to the edge and the mark well inside, one that cuts nothing wants round corners: so each is drawn
 * (`dev/pictures.ts`).
 */
const appIcons = () =>
  (
    [
      ['assets/icon-192.png', 192, 'any'],
      ['assets/icon-512.png', 512, 'any'],
      ['assets/icon-maskable-192.png', 192, 'maskable'],
      ['assets/icon-maskable-512.png', 512, 'maskable'],
      ['assets/icon-mono-512.png', 512, 'monochrome'],
    ] as const
  ).map(([path, size, purpose]) => ({
    src: asset(path),
    sizes: `${size}x${size}`,
    type: 'image/png',
    purpose,
  }));

/**
 * An installed app opens the deck, not the page that explains it. Opened once more it stays the one
 * window and hears where that leads (`in-page.ts`): led there by the browser it would load the page
 * anew, and what somebody was at would be gone. A link to the deck opens in it as well.
 */
export const asInstalled = (manifest: string): string =>
  JSON.stringify({
    ...JSON.parse(manifest),
    start_url: DECK_PATH,
    icons: appIcons(),
    launch_handler: { client_mode: 'focus-existing' },
    handle_links: 'preferred',
  });

/**
 * On an iPhone the page of an installed app goes up under the clock, which is then white on the
 * page's own ground; otherwise the phone paints a bar in a colour of its own there. The deck keeps
 * clear of it (`app.module.scss`).
 */
const UNDER_CLOCK =
  '<meta name="apple-mobile-web-app-status-bar-style" content="black-translucent">';

/** The script that is the deck is asked for with the page, and not when the page has been read. */
export const atOnce = (page: string): string => {
  const script = /data-x-entry="([^"]+)"/.exec(page)?.[1];
  const ahead = script === undefined ? '' : `<link rel="modulepreload" href="${script}">`;
  return page.replace('<head>', `<head>${UNDER_CLOCK}${ahead}`);
};

const EDITS: Readonly<Record<string, (text: string) => string>> = {
  // And what a film on a server is played through, and what a tapped message does.
  '/sw.js': (worker) => withPlays(withPeople(deckFirst(worker), DECK_PATH)),
  [DECK_PATH]: atOnce,
  '/manifest.webmanifest': asInstalled,
};

/**
 * There is one look, and it is dark. The framework writes that a page has two: where its stylesheet
 * does not come, a phone that is set to light would show the words of it on white.
 */
const inTheDark = (page: string): string =>
  page.replace(
    '<meta name="color-scheme" content="light dark">',
    '<meta name="color-scheme" content="dark">',
  );

const isPage = ({ headers }: Response): boolean =>
  headers.get('content-type')?.startsWith('text/html') === true;

const edited = async (path: string, response: Response): Promise<Response> => {
  const edit = EDITS[path];
  if (response.status !== 200 || (edit === undefined && !isPage(response))) return response;
  const text = await response.text();
  const headers = new Headers(response.headers);
  headers.delete('content-length');
  headers.delete('etag');
  return new Response(inTheDark(edit?.(text) ?? text), { status: 200, headers });
};

/** The worker fetches `/` as well, to keep it: it must get the page and not the deck under its name. */
const isVisit = (request: UltimateRequest): boolean =>
  (request.header('sec-fetch-mode') ?? 'navigate') === 'navigate';

/** Whoever has a session goes on to the deck; whether it is still good is asked there. */
const toDeck = (): Response =>
  new Response(null, {
    status: 302,
    headers: { location: DECK_PATH, 'cache-control': 'private, no-store' },
  });

/**
 * The sign-in page: somebody who is in goes on to the deck, unless it has something to say. Anybody
 * else loses what is left of a session that ran out, above all the name the page goes by.
 */
const atSignIn = (request: UltimateRequest, ctx: RequestContext, page: Response): Response => {
  if (!isAnonymous(ctx.actor)) return ctx.url.searchParams.has('why') ? page : toDeck();
  const headers = new Headers(page.headers);
  headers.append('set-cookie', nobodyCookie());
  if (readSessionCookie(request.raw, appAuth().sessions.policy) !== null) {
    headers.append('set-cookie', clearSessionCookie(appAuth().sessions.policy));
  }
  return new Response(page.body, { status: page.status, headers });
};

export const frontDoor =
  (cookieName: () => string): Middleware =>
  async (request, ctx, next) => {
    if (request.method !== 'GET') return await next(request, ctx);
    const signedIn = (request.cookie(cookieName()) ?? '') !== '';
    if (request.pathname === '/' && signedIn && isVisit(request)) return toDeck();
    const page = await edited(request.pathname, await next(request, ctx));
    return request.pathname === SIGN_IN_PATH ? atSignIn(request, ctx, page) : page;
  };
