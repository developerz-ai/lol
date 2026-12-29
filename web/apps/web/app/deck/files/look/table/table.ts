// Files of rows and columns. What one is, its first bytes say and not its name: an export called
// `.xlsx` can be a CSV file, and the other way round.
import { because } from '../errors';
import { type Book, drawBook } from '../grid/book';
import { sniff } from '../sniff';
import type { Source } from '../source';
import type { Stage, Viewer } from '../viewer';
import { openZip } from '../zip';
import { csvBook } from './csv';

/** Where the list of what is in it begins, as a number of sectors behind the first one. */
const LIST_AT = 48;
const SECTOR = 512;
/** Of that list: some 30 names, and one with a password has ten. */
const LIST = 4096;

/**
 * Whether it is a new one with a password: that is locked into a file of the old kind, under this
 * name ([MS-OFFCRYPTO] 2.3.4.4; the list is of [MS-CFB] 2.6).
 */
const isLocked = async (source: Source): Promise<boolean> => {
  const head = await source.head();
  if (head.length < SECTOR) return false;
  const at = (new DataView(head.buffer, head.byteOffset).getUint32(LIST_AT, true) + 1) * SECTOR;
  const list = await source.read(at, LIST);
  return new TextDecoder('utf-16le').decode(list).includes('EncryptedPackage');
};

/** What all sheets of an OpenDocument file stand in, or all of one that is locked. */
const OPEN: readonly string[] = ['content.xml', 'encrypted-package'];
/** Where each file of Excel begins, whatever its other parts are called: ECMA-376 part 2, 6.5. */
const PACKAGE = /^[\\/]?_rels[\\/]\.rels$/;

const zippedBook = async (stage: Stage): Promise<Book> => {
  const zip = await stage.still(openZip(stage.source));
  const names = zip.entries.map(({ name }) => name);
  return names.some((name) => OPEN.includes(name)) && !names.some((name) => PACKAGE.test(name))
    ? (await import('./ods')).odsBook(stage, zip)
    : (await import('./xlsx')).xlsxBook(stage, zip);
};

const bookOf = async (stage: Stage, called: string | undefined): Promise<Book> => {
  if (called === 'ZIP') return zippedBook(stage);
  if (called === 'Parquet') return (await import('./parquet')).parquetBook(stage);
  return csvBook(stage);
};

export const table: Viewer = async (stage, hooks) => {
  const { source, still } = stage;
  const { called } = sniff(await still(source.head()));
  if (called === 'Office 97–2003') {
    throw because((await still(isLocked(source))) ? 'locked' : 'oldExcel');
  }
  // Whatever else it is: text that begins like a picture, `BMI,age`, is a table as well, and UTF-16
  // is no text for `sniff`.
  const book = await bookOf(stage, called);
  return drawBook(stage, hooks, book);
};
