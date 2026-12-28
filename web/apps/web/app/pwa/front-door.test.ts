// What leaves this app edited, against what the installed framework really writes: an upgrade that
// writes another worker turns this red, not somebody's phone.

import type { Route } from '@ultimat3/http';
import { generateServiceWorker, generateWebManifest } from '@ultimat3/pwa';
import { expect, unitTest } from '@ultimat3/testing';
import { useDatabase } from '../../test/database';
import { ORIGIN, send } from '../../test/pipeline';
import { asInstalled, deckFirst, frontDoor } from './front-door';

useDatabase();

const { source } = generateServiceWorker(
  [
    { path: '/', surface: 'site', mode: 'static', offline: 'precache' },
    { path: '/deck', surface: 'site', mode: 'static', offline: 'precache' },
    { path: '/offline', surface: 'site', mode: 'static', offline: 'precache' },
  ],
  {
    scope: '/',
    offline: { fallback: '/offline', neverCache: [] },
    assets: [],
  } as unknown as Parameters<typeof generateServiceWorker>[1],
  'build',
);

const page = (path: string, body: string): Route => ({
  method: 'GET',
  path,
  meta: { name: path, auth: 'public' },
  handler: () =>
    new Response(body, { headers: { etag: '"old"', 'content-length': `${body.length}` } }),
});

const request = send([page('/', 'landing'), page('/deck', 'deck'), page('/sw.js', source)], {
  middleware: [frontDoor(() => '__Host-x_session')],
});

unitTest('a worker without the rule for the deck is an error, not a slow deck', () => {
  expect(() => deckFirst('const RULES=[];')).toThrow(
    expect.objectContaining({ code: 'X_LOL_WORKER_RULE' }),
  );
});

unitTest(
  'the deck is answered from the device, and every other page still from the network',
  async () => {
    const worker = await (await request('/sw.js')).text();
    expect(worker).toContain('{"p":"^/deck/?$","s":"cacheFirst","c":"precache"}');
    expect(worker).toContain('{"p":"^/$","s":"networkFirst","c":"precache"}');
    // Nothing else of the framework's own is touched; what plays films stands before it.
    expect(worker.endsWith(`\n${deckFirst(source)}`)).toBe(true);
    expect(worker.indexOf('stopImmediatePropagation')).toBeLessThan(worker.indexOf('RULES='));
  },
);

unitTest('an edited answer no longer says it is the old one', async () => {
  const answer = await request('/sw.js');
  expect(answer.headers.get('etag')).not.toBe('"old"');
  expect(answer.headers.get('content-length')).not.toBe(`${source.length}`);
});

unitTest('an installed app opens the deck', () => {
  const colors = { themeColor: '#ffffff', backgroundColor: '#ffffff' };
  const { manifest: written } = generateWebManifest({
    name: 'lol',
    tokens: { light: colors, dark: colors },
  });
  expect(written.start_url).toBe('/');
  expect(JSON.parse(asInstalled(JSON.stringify(written)))).toMatchObject({
    name: 'lol',
    scope: '/',
    start_url: '/deck',
  });
});

unitTest('each launcher gets an icon drawn for it, at an address that is served', async () => {
  const { icons } = JSON.parse(asInstalled('{"icons":[{"src":"/icons/icon-48.png"}]}'));
  const uses = icons.map(
    (icon: { purpose: string; sizes: string }) => `${icon.purpose} ${icon.sizes}`,
  );
  expect(uses).toEqual([
    'any 192x192',
    'any 512x512',
    'maskable 192x192',
    'maskable 512x512',
    'monochrome 512x512',
  ]);
  for (const { src } of icons) expect(src).toMatch(/^\/assets\/icon-.*\.png$/);
});

unitTest(
  'a visitor sees the landing page, somebody with a session goes on to the deck',
  async () => {
    expect(await (await request('/')).text()).toBe('landing');
    const signedIn = { headers: { cookie: '__Host-x_session=a.b' } };
    const back = await request('/', signedIn);
    expect(back.status).toBe(302);
    expect(new URL(back.headers.get('location') ?? '', ORIGIN).pathname).toBe('/deck');
    expect(back.headers.get('cache-control')).toContain('no-store');
    expect(await (await request('/deck', signedIn)).text()).toBe('deck');
    // The worker keeps the page itself, whoever is signed in.
    const kept = await request('/', {
      headers: { ...signedIn.headers, 'sec-fetch-mode': 'cors', 'sec-fetch-site': 'same-origin' },
    });
    expect(await kept.text()).toBe('landing');
  },
);
