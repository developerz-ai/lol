// What leaves this app edited, against what the installed framework really writes: an upgrade that
// writes another worker turns this red, not somebody's phone.

import { join } from 'node:path';
import { probeImage } from '@ultimat3/core';
import type { Route } from '@ultimat3/http';
import { generateServiceWorker, generateWebManifest } from '@ultimat3/pwa';
import { documentBaseline, renderHead } from '@ultimat3/render';
import { expect, unitTest } from '@ultimat3/testing';
import { config } from '../../../../app.config';
import { useDatabase } from '../../test/database';
import { ORIGIN, send } from '../../test/pipeline';
import { asInstalled, atOnce, deckFirst, frontDoor } from './front-door';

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

const page = (path: string, body: string, type = 'text/plain'): Route => ({
  method: 'GET',
  path,
  meta: { name: path, auth: 'public' },
  handler: () =>
    new Response(body, {
      headers: { etag: '"old"', 'content-length': `${body.length}`, 'content-type': type },
    }),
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
    // Nothing else of the framework's own is touched; what plays films and hears a tap stands
    // before it, or its own answer to a tap would come first.
    expect(worker.endsWith(`\n${deckFirst(source)}`)).toBe(true);
    expect(worker.lastIndexOf('stopImmediatePropagation')).toBeLessThan(worker.indexOf('RULES='));
    expect(worker.indexOf("'notificationclick'")).toBeLessThan(worker.indexOf('RULES='));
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

unitTest('it stays one window, and its icon leads to places that the deck knows', async () => {
  const { shortcuts = [], screenshots = [] } = config.pwa;
  const manifest = JSON.parse(asInstalled('{}'));
  // `navigate-…` would load the page anew, and take away what somebody was at.
  expect(manifest.launch_handler).toEqual({ client_mode: 'focus-existing' });
  expect(shortcuts.map(({ url }) => url)).toEqual([
    '/deck#/new/task',
    '/deck#/new/terminal',
    '/deck#/',
  ]);
  for (const { src, sizes, formFactor } of screenshots) {
    const file = join(import.meta.dir, '../../site', String(src));
    const { width, height } = probeImage(await Bun.file(file).bytes());
    expect(sizes).toBe(`${width}x${height}`);
    expect(formFactor).toBe(width > height ? 'wide' : 'narrow');
  }
});

unitTest('the deck goes up under the clock of an iPhone, and no other page', async () => {
  const head = '<!doctype html><html><head><title>x</title></head>';
  const request = send([page('/deck', head), page('/offline', head)], {
    middleware: [frontDoor(() => 'none')],
  });
  const tag = '<head><meta name="apple-mobile-web-app-status-bar-style"';
  expect(await (await request('/deck')).text()).toContain(tag);
  expect(await (await request('/offline')).text()).not.toContain('status-bar');
});

unitTest('no page is white, also where its stylesheet does not come', async () => {
  // As the framework writes it: on a phone that is set to light the browser's own ground is white.
  const head = renderHead(documentBaseline());
  expect(head).toContain('<meta name="color-scheme" content="light dark">');
  const paths = ['/', '/deck', '/offline', '/sign-in', '/deck/files/look'];
  const request = send(
    paths.map((path) => page(path, `<!doctype html><html><head>${head}</head>`, 'text/html')),
    { middleware: [frontDoor(() => 'none')] },
  );
  for (const path of paths) {
    const answer = await request(path);
    expect(await answer.text()).toContain('<meta name="color-scheme" content="dark">');
    expect(answer.headers.get('etag')).not.toBe('"old"');
  }
});

unitTest('the script that is the deck is asked for with the page', async () => {
  const body = (script: string) =>
    `<!doctype html><html><head><title>x</title></head><body><div data-x-island="deck-1" ${script}></div></body></html>`;
  const named = body('data-x-entry="/islands/deck-1a2b.js"');
  const request = send([page('/deck', named), page('/offline', named)], {
    middleware: [frontDoor(() => 'none')],
  });
  const tag = '<link rel="modulepreload" href="/islands/deck-1a2b.js">';
  expect((await (await request('/deck')).text()).split('<title>')[0]).toContain(tag);
  expect(await (await request('/offline')).text()).not.toContain('modulepreload');
  expect(atOnce(body(''))).not.toContain('modulepreload');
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
