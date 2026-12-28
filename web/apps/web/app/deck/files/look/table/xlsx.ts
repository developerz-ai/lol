// The sheets of an Excel file as tables.
import { because } from '../errors';
import type { Book } from '../grid/book';
import type { Stage } from '../viewer';

export const xlsxBook = async (_stage: Stage): Promise<Book> => {
  throw because('broken');
};
