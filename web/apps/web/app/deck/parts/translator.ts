// The deck's strings. `t()` of the server does not cross into an island, so its sentences are part
// of the script (`@web/i18n/deck`) and this builds the same translator over them.
import type { Translator } from '@ultimat3/i18n';
import { type CatalogSubset, subsetTranslator } from '@ultimat3/i18n/subset';
import type { AppCatalog } from '@web/i18n';

export type DeckTranslator = Translator<AppCatalog>;

/** They hold the keys of the deck's namespaces; the type is the whole catalog's. */
export const translatorOf = (strings: CatalogSubset): DeckTranslator =>
  subsetTranslator(strings) as unknown as DeckTranslator;
