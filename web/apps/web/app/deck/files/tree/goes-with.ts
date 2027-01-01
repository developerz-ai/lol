// What goes with a file or a folder that is deleted, and whether it can be brought back.
import { isUnder } from '../paths';

/**
 * Whether the last commit has it as it is; `some`: a part of the folder, or the file as it was once;
 * `undefined`: nobody can say. Never more than is known: who reads it deletes by it.
 */
type Backed = 'all' | 'some' | 'none' | undefined;

interface KnownOf {
  readonly path: string;
  readonly kind: 'dir' | 'file';
  /** Whether git keeps this folder at all. */
  readonly isRepo: boolean;
  /** Absolute, of what is not as it was. */
  readonly changed: ReadonlyMap<string, { readonly state: 'new' | 'changed' | 'gone' }>;
  /** More has changed than is in `changed`, or has since: what is not in it may be new as well. */
  readonly isCut: boolean;
  /** Absolute: the files that git keeps or would keep. `undefined`: not read yet, or not all. */
  readonly names: readonly string[] | undefined;
}

/** What is known of a file or a folder that is about to go. */
export const goesWith = ({ path, kind, isRepo, changed, isCut, names }: KnownOf) => {
  const isHere = (each: string): boolean => (kind === 'file' ? each === path : isUnder(path, each));
  const files = names?.filter(isHere);
  const isNew = (each: string): boolean => changed.get(each)?.state === 'new';
  const backed = ((): Backed => {
    if (!isRepo) return 'none';
    // The last commit has another one than is there.
    if ([...changed].some(([each, { state }]) => state !== 'new' && isHere(each))) return 'some';
    if (kind === 'file' && isNew(path)) return 'none';
    if (files === undefined) return undefined;
    // New all of them, or none of its names: git was told to look away from it.
    if (files.every(isNew)) return 'none';
    if (isCut) return undefined;
    // What git ignores in a folder is in neither list.
    return kind === 'file' ? 'all' : 'some';
  })();
  return { count: files?.length, backed };
};
