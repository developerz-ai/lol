// The strings of the viewers, as part of their script: they are loaded with the first file that is
// drawn, and the deck does not carry them. With them the few of the deck that its parts say there.
import type { CatalogSubset } from '@ultimat3/i18n/subset';
import deck from '../catalogs/en/deck.json';
import look from '../catalogs/en/look.json';
import { flat } from './flat';

const { busy, close, copied, copy, retry } = deck;

export const lookStrings: CatalogSubset = {
  locale: 'en',
  catalog: Object.fromEntries(flat({ look, deck: { busy, close, copied, copy, retry } })),
};
