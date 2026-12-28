// The tables of a database that is one file. Of the kinds that end in `.db` only SQLite is read.
import { drawBook } from '../grid/book';
import { other } from '../other';
import { sniff } from '../sniff';
import type { Viewer } from '../viewer';
import { sqliteBook } from './sqlite';

export const database: Viewer = async (stage, hooks) => {
  if (sniff(await stage.source.head()).called !== 'SQLite') return other(stage, hooks);
  return drawBook(stage, hooks, await sqliteBook(stage));
};
