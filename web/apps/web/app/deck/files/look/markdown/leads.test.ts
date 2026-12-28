import { expect, test } from '@ultimat3/testing';
import { leads, slugs } from './leads';

test('a link of a document leads into itself, or to a file from its folder', () => {
  const from = '/srv/docs/a.md';
  const all = {
    'b.md': { path: '/srv/docs/b.md' },
    '../src/a%20b.ts#L42': { path: '/srv/src/a b.ts', line: 42 },
    'b.md?plain=1#L3-L9': { path: '/srv/docs/b.md', line: 3 },
    'b.md#some-heading': { path: '/srv/docs/b.md' },
    '100%.md': { path: '/srv/docs/100%.md' },
    '.env': { path: '/srv/docs/.env' },
    '#Gr%C3%B6%C3%9Fe': { heading: 'größe' },
  };
  for (const [href, lead] of Object.entries(all))
    expect([href, leads(from, href)]).toEqual([href, lead]);
});

test('what is of a site, of the net, a folder or nothing leads nowhere', () => {
  for (const href of [
    '/docs/a.md',
    '//example.com',
    'https://example.com',
    'javascript:x',
    'file:/etc',
    '#',
    '',
    '../',
    '..',
    '.',
    'docs/',
  ]) {
    expect([href, leads('/srv/docs/a.md', href)]).toEqual([href, undefined]);
  }
});

test('headings have the addresses GitHub gives them, each its own', () => {
  const slug = slugs();
  expect(['What is `left`, to do?', 'Größe & more', 'More', 'more', 'MORE'].map(slug)).toEqual([
    'what-is-left-to-do',
    'größe--more',
    'more',
    'more-1',
    'more-2',
  ]);
  // One that is called as the second of another is the next one, and the second keeps its address.
  const api = slugs();
  expect(['API', 'API', 'API-1', 'API', 'API-1'].map(api)).toEqual([
    'api',
    'api-1',
    'api-1-1',
    'api-2',
    'api-1-2',
  ]);
});
