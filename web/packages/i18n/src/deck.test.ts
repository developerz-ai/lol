import { expect, unitTest } from '@ultimat3/testing';
import { deckStrings } from './deck';
import { catalogs } from './index';

unitTest('the deck carries every string of its namespaces, as the server has them', () => {
  const server = catalogs.catalogs[catalogs.default] as Readonly<Record<string, string>>;
  const spaces = new Set(Object.keys(deckStrings.catalog).map((key) => key.split('.')[0]));
  expect([...spaces].sort()).toEqual(expect.arrayContaining(['deck', 'session', 'start', 'term']));
  const theirs = Object.entries(server).filter(([key]) => spaces.has(key.split('.')[0]));
  expect(Object.entries(deckStrings.catalog).sort()).toEqual(theirs.sort());
});

unitTest('no string of the pages before the sign-in is shipped with the deck', () => {
  expect(Object.keys(deckStrings.catalog).filter((key) => key.startsWith('hub.'))).toEqual([]);
});
