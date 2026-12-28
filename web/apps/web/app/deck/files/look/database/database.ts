// The tables of a database that is one file. Of the kinds that end in `.db` only SQLite is read.
import { make } from '../dom';
import { drawBook } from '../grid/book';
import { other } from '../other';
import { sniff } from '../sniff';
import type { Viewer } from '../viewer';
import { sqliteBook } from './sqlite';

export const database: Viewer = async (stage, hooks) => {
  if (sniff(await stage.source.head()).called !== 'SQLite') return other(stage, hooks);
  const book = await sqliteBook(stage);
  if (book.length > 0) return drawBook(stage, hooks, book);
  stage.el.append(make('div', 'other', [make('p', 'note', [stage.t('look.database.none')])]));
  return { dispose: () => undefined };
};
