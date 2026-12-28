// An address for a picture of the server, which the browser draws and never runs.
import { because } from '../errors';
import { sniff } from '../sniff';
import type { Progress, Source } from '../source';
import { MOST_WORK, workIn } from './work';

/** As text in the address of the picture, which is a third longer. */
const MOST_DRAWING = 8 * 1024 * 1024;

export interface Address {
  readonly src: string;
  readonly letGo: () => void;
}

/**
 * A drawing is a document that can hold scripts. In an `<img>` none of them runs and nothing is
 * loaded for it. Its address holds the whole of it: opened in a tab of its own, as a menu offers, it
 * belongs to nobody, where the address of a blob would be a page of ours.
 */
export const drawingAt = async (
  source: Source,
  progress?: Progress,
): Promise<Address & { readonly work: number }> => {
  const text = new TextDecoder().decode(await source.whole(MOST_DRAWING, progress));
  const work = workIn(text);
  if (work > MOST_WORK) throw because('tooMuch');
  return {
    work,
    src: `data:image/svg+xml;charset=utf-8,${encodeURIComponent(text)}`,
    letGo: () => undefined,
  };
};

export const pictureAt = async (
  source: Source,
  most: number,
  progress?: Progress,
): Promise<Address> => {
  // By what it is and not by its name: it is never anything that could be a page.
  const { mime = '' } = sniff(await source.head());
  if (!mime.startsWith('image/')) throw because('broken');
  const src = URL.createObjectURL(await source.blob(most, mime, progress));
  return { src, letGo: () => URL.revokeObjectURL(src) };
};
