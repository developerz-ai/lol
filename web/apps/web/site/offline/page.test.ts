import { expect, renderRoute, unitTest } from '@ultimat3/testing';
import * as page from './page';

unitTest(
  'the page for no network needs none, and leads to what is kept on the device',
  async () => {
    const view = await renderRoute(page, { url: 'https://hub.example.com/offline' });
    expect(view.islands).toEqual([]);
    expect(page.config.render).toBe('static');
    expect(page.config.offline).toBe('precache');
    expect(view.meta.robots?.index).toBe(false);
    expect(view.html).toContain('href="/deck"');
  },
);
