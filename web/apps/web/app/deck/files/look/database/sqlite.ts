// A SQLite file, read by the page: https://www.sqlite.org/fileformat2.html
import { because } from '../errors';
import type { Book } from '../grid/book';
import type { Stage } from '../viewer';

export const sqliteBook = async (_stage: Stage): Promise<Book> => {
  throw because('broken');
};
