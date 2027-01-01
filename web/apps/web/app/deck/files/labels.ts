// What is written on the tabs of the files that are open.
import type { Tab } from './moves';
import { above, shownName } from './paths';

/** Of two files with one name the folder says which is which. */
export const labelsOf = (
  tabs: readonly Tab[],
): ReadonlyMap<string, { readonly name: string; readonly folder: string | undefined }> => {
  const names = tabs.map(({ path }) => shownName(path));
  return new Map(
    tabs.map(({ path }, at) => {
      const name = names[at] ?? '';
      const isTwice = names.filter((each) => each === name).length > 1;
      return [path, { name, folder: isTwice ? shownName(above(path)) : undefined }];
    }),
  );
};
