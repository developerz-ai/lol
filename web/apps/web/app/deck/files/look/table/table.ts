// Files of rows and columns. What one is, its first bytes say and not its name: an export called
// `.xlsx` can be a CSV file, and the other way round.
import { drawBook } from '../grid/book';
import { sniff } from '../sniff';
import type { Viewer } from '../viewer';
import { csvBook } from './csv';

export const table: Viewer = async (stage, hooks) => {
  const { is } = sniff(await stage.source.head());
  const book =
    is === 'text' || is === 'empty'
      ? await csvBook(stage)
      : await (await import('./xlsx')).xlsxBook(stage);
  return drawBook(stage, hooks, book);
};
