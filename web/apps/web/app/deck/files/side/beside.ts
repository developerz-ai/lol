// The files that are changed in the order of the list, to go from one to the next.
import type { ChangedFile } from '@web/protocol';
import { inOrder } from '../../git/order';
import type { Told } from '../repos-here';

/** All of them from top to bottom, as they stand there. */
const listed = (repos: readonly Told[]): readonly ChangedFile[] =>
  repos.flatMap(({ said }) => inOrder(said.files));

/** The one after this file, or before it; `undefined` past the last and the first. */
export const beside = (
  repos: readonly Told[],
  path: string,
  way: 1 | -1,
): ChangedFile | undefined => {
  const all = listed(repos);
  const at = all.findIndex((each) => each.path === path);
  // One that is not among them is where all of them begin, or end.
  if (at < 0) return all.at(way === 1 ? 0 : -1);
  return at + way < 0 ? undefined : all[at + way];
};
