// A CSV or TSV file as a table.
import { because } from '../errors';
import type { Book } from '../grid/book';
import type { Stage } from '../viewer';

export const csvBook = async (_stage: Stage): Promise<Book> => {
  throw because('broken');
};
