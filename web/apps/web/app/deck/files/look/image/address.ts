// An address for a picture of the server, which the browser draws and never runs.
import { make } from '../dom';
import { because } from '../errors';
import { sniff } from '../sniff';
import type { Progress, Source } from '../source';
import { MOST_WORK, workIn } from './work';

/** Of a picture that comes by itself, or out of something else. */
export const MOST_PIXELS = 64 * 1024 * 1024;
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

/**
 * Refuses a picture with more pixels than `most`: drawn, each is four bytes, and a few packed ones can
 * be a thousand million of them. One that has loaded and is on no page has a size, and nothing of it is
 * unpacked yet. Answers how many it has.
 */
export const measure = async (src: string, most = MOST_PIXELS): Promise<number> => {
  const image = make('img');
  await new Promise((resolve, reject) => {
    image.addEventListener('load', resolve);
    image.addEventListener('error', () => reject(because('broken')));
    image.src = src;
  });
  const { naturalWidth: width, naturalHeight: height } = image;
  const pixels = width * height;
  if (pixels > most) {
    throw because('manyPixels', { width: String(width), height: String(height) });
  }
  return pixels;
};

export const pictureAt = async (
  source: Source,
  most: { readonly bytes: number; readonly pixels?: number },
  progress?: Progress,
): Promise<Address & { readonly pixels: number }> => {
  // By what it is and not by its name: it is never anything that could be a page.
  const { mime = '' } = sniff(await source.head());
  if (!mime.startsWith('image/')) throw because('broken');
  const src = URL.createObjectURL(await source.blob(most.bytes, mime, progress));
  const letGo = (): void => URL.revokeObjectURL(src);
  try {
    return { src, letGo, pixels: await measure(src, most.pixels) };
  } catch (error) {
    letGo();
    throw error;
  }
};
