import { expect, renderRoute, unitTest } from '@ultimat3/testing';
import { useT } from '@web/i18n';
import { RELAY_INSTALL } from '../shared/relay-install';
import * as page from './page';

const url = 'https://hub.example.com/';

unitTest('nobody is signed in on it, and its one script is the copy button', async () => {
  const view = await renderRoute(page, { url });
  expect(page.config.render).toBe('static');
  expect(view.islands.map((one) => one.entry)).toEqual(['./copy.island.tsx']);
  // Before that script is there, or without it: the command, and a button that looks the same.
  expect(view.text).toContain(RELAY_INSTALL);
  expect(view.html).toMatch(/<button[^>]*aria-label="Copy the command"/);
});

unitTest('it has one heading, one button to GitHub, and says where the keys are', async () => {
  const t = useT();
  const view = await renderRoute(page, { url });
  expect(view.html.match(/<h1\b/g)).toHaveLength(1);
  expect(view.html.match(/href="\/auth\/sso\/github"/g)).toHaveLength(1);
  expect(view.text).toContain(t('hub.home.headline'));
  expect(view.text).toContain(t('hub.home.keysBody'));
  expect(view.html).toContain('https://developerz-ai.github.io/lol/');
  expect(view.text).not.toContain('⟦');
});

unitTest('a link to it has a picture in a chat', async () => {
  const { meta } = await renderRoute(page, { url });
  expect(meta.twitter?.card).toBe('summary_large_image');
  expect(meta.og?.image).toMatchObject({
    url: expect.stringMatching(/^\/assets\/og.*\.png$/),
    width: 1200,
    height: 630,
  });
});

unitTest(
  'the picture has its size before it is there, and a phone loads only its own',
  async () => {
    const view = await renderRoute(page, { url });
    const pictures = view.html.match(/<img\b[^>]*>/g) ?? [];
    expect(pictures.map((each) => /\/assets\/deck-(\w+)/.exec(each)?.[1])).toEqual([
      'phone',
      'desktop',
      'files',
    ]);
    for (const each of pictures) expect(each).toMatch(/width="\d+" height="\d+"/);
    // What is seen first is asked for first, what is far below when somebody comes near it.
    expect(pictures.map((each) => /(?:fetchpriority|loading)="(\w+)"/.exec(each)?.[1])).toEqual([
      'high',
      undefined,
      'lazy',
    ]);
    // Each wide one has nothing in its place there.
    const wide = view.html.match(/<picture\b.*?<\/picture>/gs) ?? [];
    expect(wide).toHaveLength(2);
    for (const each of wide) {
      expect(each).toMatch(/^<picture[^>]*><source media="\(max-width: 767px\)" srcset="data:/);
    }
  },
);
