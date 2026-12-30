// The strings of the viewers, as part of their script: they are loaded with the first file that is
// drawn, and the deck does not carry them. With them the few of the deck that its parts say there,
// by their names: the bundler leaves the others out only then.
import type { CatalogSubset } from '@ultimat3/i18n/subset';
import { busy, close, copied, copy, retry } from '../catalogs/en/deck.json';
import look from '../catalogs/en/look.json';
import { flat } from './flat';

export const lookStrings: CatalogSubset = {
  locale: 'en',
  catalog: Object.fromEntries(flat({ look, deck: { busy, close, copied, copy, retry } })),
};
