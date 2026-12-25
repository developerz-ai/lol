// The deck's own strings, as part of its script. A page hands an island at most 16 kB, and these
// are more; in the script they are fetched once and kept until they change.
import type { CatalogSubset } from '@ultimat3/i18n/subset';
import deck from '../catalogs/en/deck.json';
import session from '../catalogs/en/session.json';
import setup from '../catalogs/en/setup.json';
import start from '../catalogs/en/start.json';
import term from '../catalogs/en/term.json';

interface Nested {
  readonly [key: string]: string | Nested;
}

/** `{ deck: { title } }` as `deck.title`: the framework's own does it on the server only. */
const flat = (from: Nested, prefix = ''): [string, string][] =>
  Object.entries(from).flatMap(([key, value]): [string, string][] =>
    typeof value === 'string' ? [[prefix + key, value]] : flat(value, `${prefix}${key}.`),
  );

/** A new namespace of the deck gets its line here. */
export const deckStrings: CatalogSubset = {
  locale: 'en',
  catalog: Object.fromEntries(flat({ deck, session, setup, start, term })),
};
