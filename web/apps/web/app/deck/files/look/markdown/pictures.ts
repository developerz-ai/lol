// The pictures of a document. They are asked for when they come near, and each is kept until the window
// is closed: so all of them together have one measure, and what has no room in it is its words.
import { asSeen } from '../../../parts/from-relay';
import { because } from '../errors';
import { type Address, drawingAt, pictureAt } from '../image/address';
import { MOST_WORK } from '../image/work';
import { Lane } from '../lane';
import type { Source } from '../source';
import type { Stage } from '../viewer';

export interface Wanted {
  readonly from: Source;
  /** An SVG. */
  readonly isDrawing: boolean;
  /** Stands in its place when it is not shown. */
  readonly words: string;
}

const MOST_PICTURE = 16 * 1024 * 1024;
/** Of all that were near: each is kept until the window is closed. */
const MOST_PICTURES = 128 * 1024 * 1024;
/** Of all of them together, each four bytes once it is drawn. */
const MOST_DRAWN = 256 * 1024 * 1024;
/** So many may be too large for what is left of that; after them no other is asked for. */
const MOST_MISSES = 10;
/** Asked for before it is seen. */
const NEAR = '600px 0px';

/** Each of `pictures` is taken out of it when it comes near. Answers how to let go of them all. */
export const showNear = (
  { signal }: Stage,
  scroller: HTMLElement,
  pictures: Map<Element, Wanted>,
): (() => void) => {
  const letGo: (() => void)[] = [];
  /** For all the drawings in it: a page of heavy ones stands still as long as one that is too heavy. */
  let work = MOST_WORK;
  /** The same for the bytes of all of its pictures. */
  let room = MOST_PICTURES;
  let pixels = MOST_DRAWN;
  let misses = MOST_MISSES;
  /** Two at a time, so that the others are not asked for after so many misses. */
  const turns = new Lane();
  const drawn = async (from: Source): Promise<Address> => {
    if (work < 0) throw because('tooMuch');
    const address = await drawingAt(from);
    work -= address.work;
    if (work < 0) throw because('tooMuch');
    return address;
  };
  const loaded = async (from: Source): Promise<Address> => {
    const address = await pictureAt(from, { bytes: MOST_PICTURE });
    if (address.pixels > pixels) {
      address.letGo();
      misses = Math.max(0, misses - 1);
      throw because('tooMuch');
    }
    pixels -= address.pixels;
    return address;
  };
  const show = async (image: HTMLImageElement, { from, isDrawing, words }: Wanted) => {
    try {
      if (misses === 0) throw because('tooMuch');
      const size = await from.size();
      if (size > Math.min(MOST_PICTURE, room)) {
        misses = Math.max(0, misses - 1);
        throw because('tooMuch');
      }
      room -= size;
      const { src, letGo: end } = await (isDrawing ? drawn(from) : loaded(from));
      if (signal.aborted) return end();
      letGo.push(end);
      image.src = src;
    } catch {
      // Not there, no picture, or too much of one.
      // Its path was decoded after the text it stood in was cleaned.
      if (!signal.aborted) image.replaceWith(asSeen(words));
    }
  };
  const seen = new IntersectionObserver(
    (entries) => {
      for (const { target, isIntersecting } of entries) {
        if (!isIntersecting) continue;
        seen.unobserve(target);
        const wanted = pictures.get(target);
        pictures.delete(target);
        if (wanted !== undefined) void turns.run(() => show(target as HTMLImageElement, wanted));
      }
    },
    { root: scroller, rootMargin: NEAR },
  );
  for (const image of pictures.keys()) seen.observe(image);
  return () => {
    seen.disconnect();
    for (const end of letGo) end();
  };
};
