// What every kind of archive is read into: the names of what is in it, and a way to each.
import type { Bytes } from '../source';

/** Why there is no more: that was all, there is more than is read here, or the rest cannot be read. */
export type End = 'all' | 'more' | 'cut';

export interface Part {
  readonly bytes: Bytes;
  /** Or it is all there, and not what was packed. */
  readonly end: End | 'damaged';
}

export interface Item {
  /** As the archive has it: `a/b.txt`, or anything else. */
  readonly name: string;
  readonly is: 'file' | 'folder' | 'link' | 'other';
  /** Unpacked, as the archive says it. A plain `.gz` does not. */
  readonly size?: number;
  /** Where a link leads. */
  readonly to?: string;
  /** Its first bytes, `most` at most; there is none where nothing can be shown of it. */
  readonly read?: (most: number, signal: AbortSignal) => Promise<Part>;
}

export type Held =
  | { readonly is: 'one'; readonly item: Item }
  | { readonly is: 'many'; readonly items: readonly Item[]; readonly end: End };

/** Of something that is said to be so large: fewer came where the archive is cut. */
export const partOf = (bytes: Bytes, size: number, most: number): Part => {
  if (bytes.length < Math.min(size, most)) return { bytes, end: 'cut' };
  return { bytes, end: size > most ? 'more' : 'all' };
};
