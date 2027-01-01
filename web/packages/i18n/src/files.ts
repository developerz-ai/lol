// The strings of the files window, as part of its script: the deck does not carry them until
// somebody opens it. The parts of the deck that are used in it say theirs, so those are there too.
import type { CatalogSubset } from '@ultimat3/i18n/subset';
import diff from '../catalogs/en/diff.json';
import edit from '../catalogs/en/edit.json';
import git from '../catalogs/en/git.json';
import tree from '../catalogs/en/tree.json';
import { deckStrings } from './deck';
import { flat } from './flat';

export const filesStrings: CatalogSubset = {
  locale: 'en',
  catalog: { ...deckStrings.catalog, ...Object.fromEntries(flat({ diff, edit, git, tree })) },
};
