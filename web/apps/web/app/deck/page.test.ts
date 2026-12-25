import { expect, renderRoute, unitTest } from '@ultimat3/testing';
import * as page from './page';

const url = 'https://hub.example.com/deck';

unitTest(
  'the page of the deck is the same for everybody, and search engines leave it out',
  async () => {
    const view = await renderRoute(page, { url });
    expect(page.config.render).toBe('ssr');
    // Nothing of its own to load, and nobody it is refused to.
    expect(page.config).not.toHaveProperty('policy');
    expect(page.config.offline).toBe('precache');
    expect(view.meta.robots).toMatchObject({ index: false });
    expect(view.html).not.toContain('⟦');
  },
);

unitTest('it is one island and a word until that is there', async () => {
  const view = await renderRoute(page, { url });
  expect(view.islands).toHaveLength(1);
  expect(view.text.trim()).not.toBe('');
});
