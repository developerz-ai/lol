// The sheets of an Excel file as tables: a zip of XML, whose parts are found through the relations
// between them and never by their names. https://ecma-international.org/publications-and-standards/standards/ecma-376/
// Shown is what the file says of each cell: no formula is worked out, the value it had last stands there.
// Pictures, charts, colours, widths and remarks are left out, and rows and columns that are hidden are
// there like the others.
import { because } from '../errors';
import type { Book, Leaf } from '../grid/book';
import { besideOf } from '../source';
import type { Still } from '../still';
import type { Stage } from '../viewer';
import { openZip } from '../zip';
import { readSheet } from './xlsx/sheet';
import { readLooks, readTexts, seen } from './xlsx/words';
import { readXml, textOf } from './xlsx/xml';

/** Of one part, packed: what comes over the line that the terminals share. */
const MOST_PACKED = 32 * 1024 * 1024;
/** Of a sheet, unpacked: as many cells as are kept of one have some 130 MB. */
const MOST_SHEET = 160 * 1024 * 1024;
/** Of the texts, which stay in memory as long as the file is open. */
const MOST_TEXT = 96 * 1024 * 1024;
/** Of the names of the sheets, or of the looks of cells: files that went through many hands have some MB. */
const MOST_OTHER = 16 * 1024 * 1024;
/** Each is a button to press. */
const MOST_SHEETS = 1000;

/** Where a part leads, and to what: `worksheet`, `styles`. */
interface Relation {
  readonly id: string | undefined;
  readonly kind: string;
  readonly path: string;
}

/** With the slash before it that a relation can have, and in small letters: they are alike here. */
const pathOf = (from: string, to: string): string =>
  besideOf(to.startsWith('/') ? '/' : from, to).toLowerCase();

const relationsOf = async (
  part: string,
  still: Still,
  from: string,
): Promise<readonly Relation[]> => {
  const relations: Relation[] = [];
  await readXml(part, still, (tag) => {
    if (tag.name !== 'Relationship') return;
    const type = tag.said('Type') ?? '';
    relations.push({
      id: tag.said('Id'),
      // What stands before it is another one in the strict kind of these files.
      kind: type.slice(type.lastIndexOf('/') + 1),
      path: pathOf(from, tag.said('Target') ?? ''),
    });
  });
  return relations;
};

interface Sheet {
  readonly name: string;
  readonly id: string | undefined;
  readonly isHidden: boolean;
}

const sheetsOf = async (part: string, still: Still) => {
  const sheets: Sheet[] = [];
  let is1904 = false;
  await readXml(part, still, (tag) => {
    if (tag.name === 'workbookPr') {
      is1904 = ['1', 'true'].includes(tag.said('date1904') ?? '');
    }
    if (tag.name !== 'sheet') return;
    if (sheets.length === MOST_SHEETS) throw because('tooLong');
    sheets.push({
      name: seen(tag.said('name') ?? ''),
      id: tag.said(':id'),
      isHidden: (tag.said('state') ?? 'visible') !== 'visible',
    });
  });
  return { sheets, is1904 };
};

export const xlsxBook = async (stage: Stage): Promise<Book> => {
  const { still, t } = stage;
  const { entries, unpack } = await still(openZip(stage.source));
  const parts = new Map(
    entries.map((entry) => [pathOf('/', entry.name.replaceAll('\\', '/')), entry]),
  );
  const read = async (path: string, most: number): Promise<string> => {
    const entry = parts.get(path);
    if (entry === undefined) throw because('broken');
    if (entry.packed > MOST_PACKED) throw because('tooBig', { most: '32 MB' });
    if (entry.size > most) throw because('tooLong');
    return textOf(await still(unpack(entry, most)));
  };
  const relations = async (from: string): Promise<readonly Relation[]> => {
    const at = from.lastIndexOf('/') + 1;
    const part = `${from.slice(0, at)}_rels/${from.slice(at)}.rels`;
    return relationsOf(await read(part, MOST_OTHER), still, from);
  };
  const main = (await relations('/')).find(({ kind }) => kind === 'officeDocument');
  if (main === undefined) throw because('broken');
  const [{ sheets, is1904 }, related] = await Promise.all([
    read(main.path, MOST_OTHER).then((part) => sheetsOf(part, still)),
    relations(main.path),
  ]);
  /** Of these there is one or none. */
  const shared = async <T>(
    name: string,
    most: number,
    by: (part: string) => Promise<readonly T[]>,
  ): Promise<readonly T[]> => {
    const path = related.find(({ kind }) => kind === name)?.path;
    return path === undefined ? [] : by(await read(path, most));
  };
  const [texts, looks] = await Promise.all([
    shared('sharedStrings', MOST_TEXT, (part) => readTexts(part, still)),
    shared('styles', MOST_OTHER, (part) => readLooks(part, still, is1904)),
  ]);

  const byId = new Map(related.map((relation) => [relation.id, relation]));
  const leafOf = ({ name, id, isHidden }: Sheet): Leaf | undefined => {
    const relation = byId.get(id);
    // A chart that has a sheet for itself, a dialog, macros from before 1997.
    if (relation !== undefined && relation.kind !== 'worksheet') return undefined;
    return {
      name: isHidden ? t('look.grid.hidden', { name }) : name,
      open: async () =>
        readSheet(await read(relation?.path ?? '', MOST_SHEET), { texts, looks, is1904, still, t }),
    };
  };
  // Hidden ones often hold what the others are made of: they are there, after all that are not.
  const book = [false, true].flatMap((isLater) =>
    sheets.flatMap((sheet) => (sheet.isHidden === isLater ? (leafOf(sheet) ?? []) : [])),
  );
  if (book.length === 0) throw because('broken');
  return book;
};
