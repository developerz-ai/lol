// The deck's own strings, as part of its script. A page hands an island at most 16 kB, and these
// are more; in the script they are fetched once and kept until they change.
import type { CatalogSubset } from '@ultimat3/i18n/subset';
import deck from '../catalogs/en/deck.json';
import session from '../catalogs/en/session.json';
import setup from '../catalogs/en/setup.json';
import start from '../catalogs/en/start.json';
import term from '../catalogs/en/term.json';
import { flat } from './flat';

/** A new namespace of the deck gets its line here. */
export const deckStrings: CatalogSubset = {
  locale: 'en',
  catalog: Object.fromEntries(flat({ deck, session, setup, start, term })),
};
