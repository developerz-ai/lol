// The parts of a workbook: each is XML, packed in a zip, and is read when somebody needs it.
import { because } from '../errors';
import type { Still } from '../still';
import type { Zip } from '../zip';
import { textOf } from './xlsx/xml';

/** Of one part, packed: what comes over the line that the terminals share. */
const MOST_PACKED = 32 * 1024 * 1024;
/** Each is a button to press. */
export const MOST_SHEETS = 1000;

/** `called`: the names of the zip as they are asked for. A part that is not there is a broken file. */
export const partsOf = (
  { entries, unpack }: Zip,
  still: Still,
  called: (name: string) => string,
): ((name: string, most: number) => Promise<string>) => {
  const parts = new Map(entries.map((entry) => [called(entry.name), entry]));
  return async (name, most) => {
    const entry = parts.get(name);
    if (entry === undefined) throw because('broken');
    if (entry.packed > MOST_PACKED) throw because('tooBig', { most: '32 MB' });
    if (entry.size > most) throw because('tooLong');
    return textOf(await still(unpack(entry, most)));
  };
};
