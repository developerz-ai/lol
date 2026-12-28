// What stands beside a database while SQLite changes it in its place: the pages as they were before.
// It is emptied or taken away when the change is whole, so one with pages in it says that rows here
// can be from the middle of one. https://www.sqlite.org/fileformat2.html#the_rollback_journal
import type { Stage } from '../viewer';
import { unlessGone } from './wal';

const SIGN = [0xd9, 0xd5, 0x05, 0xf9, 0x20, 0xa1, 0x63, 0xd7] as const;
/** After its sign it says how many pages are in it. */
const LENGTH = SIGN.length + 4;

/** Whether a change of the database at `path` was begun that is in the file already, all of it or some. */
export const isBegun = async (stage: Stage, path: string): Promise<boolean> => {
  const journal = stage.source.at(`${path}-journal`);
  const head = await stage.still(journal.head()).catch(unlessGone);
  if (head === undefined || head.length < LENGTH) return false;
  const isOne = SIGN.every((byte, at) => head[at] === byte);
  // None are said while all of the change is still in the memory of the program that makes it.
  return isOne && head.subarray(SIGN.length, LENGTH).some((byte) => byte > 0);
};
