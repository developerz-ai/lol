// What the sheets of a file share: their texts, each written once, and how their numbers are shown.
import { asSeen } from '../../../../parts/from-relay';
import { because } from '../../errors';
import type { Still } from '../../still';
import { type Format, formatOf, knownFormat } from './format';
import { MOST_LETTERS, MOST_SIGNS, readXml } from './xml';

/**
 * Different texts of a whole file: at some 60 bytes each a hundred megabytes of memory. A sheet with a
 * text of its own in each cell has as many as cells are read of one.
 */
export const MOST_TEXTS = 2_000_000;
/** Of a cell: some more than Excel has. */
export const MOST_LOOKS = 65_535;

/** A text as it is shown, and no longer than one can be. */
export const shown = (letters: string): string => {
  if (letters.length <= MOST_LETTERS) return asSeen(letters);
  // Not in the middle of one that takes two places.
  return asSeen(`${letters.slice(0, MOST_LETTERS).replace(/[\ud800-\udbff]$/, '')}…`);
};

/**
 * `_x000D_` is a sign that XML cannot say. Of a long text it takes some milliseconds to be made ready,
 * so that is done once for each when it is read, and not in each cell that names it.
 */
export const seen = (text: string): string =>
  shown(
    text
      .slice(0, MOST_SIGNS)
      .replace(/_x([\dA-Fa-f]{4})_/g, (_, code: string) =>
        String.fromCharCode(Number.parseInt(code, 16)),
      ),
  );

/** The texts that cells name by their number. How it is to be read aloud in Japanese is none of it. */
export const readTexts = async (part: string, still: Still): Promise<readonly string[]> => {
  const texts: string[] = [];
  let text = '';
  let isAloud = false;
  await readXml(
    part,
    still,
    (tag) => {
      if (tag.name === 't' && !isAloud) text += tag.words();
      else if (tag.name === 'rPh') isAloud = true;
      else if (tag.name === 'si') text = '';
    },
    ({ name }) => {
      if (name === 'rPh') isAloud = false;
      if (name !== 'si') return;
      if (texts.length === MOST_TEXTS) throw because('tooLong');
      texts.push(seen(text));
    },
  );
  return texts;
};

/** Its pattern is read when a cell first has it: a file can name thousands that no cell has. */
export type Look = () => Format;

const lookOf = (read: () => Format): Look => {
  let format: Format | undefined;
  return () => {
    format ??= read();
    return format;
  };
};

/** How the numbers of a cell are shown, by the look it names. */
export const readLooks = async (
  part: string,
  still: Still,
  is1904: boolean,
): Promise<readonly Look[]> => {
  const own = new Map<number, string>();
  const looks: number[] = [];
  let list = '';
  await readXml(part, still, (tag) => {
    // The same elements stand in other lists as well: for looks that have a name, or a condition.
    if (['numFmts', 'cellXfs', 'cellStyleXfs', 'dxfs'].includes(tag.name)) list = tag.name;
    if (tag.name === 'numFmt' && list === 'numFmts') {
      own.set(Number(tag.said('numFmtId')), tag.said('formatCode') ?? '');
    }
    if (tag.name !== 'xf' || list !== 'cellXfs') return;
    if (looks.length === MOST_LOOKS) throw because('tooLong');
    looks.push(Number(tag.said('numFmtId') ?? 0));
  });
  const made = new Map<number, Look>();
  return looks.map((id) => {
    const pattern = own.get(id);
    const look =
      made.get(id) ??
      lookOf(() => (pattern === undefined ? knownFormat(id, is1904) : formatOf(pattern, is1904)));
    made.set(id, look);
    return look;
  });
};
