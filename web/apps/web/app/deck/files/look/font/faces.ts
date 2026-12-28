// A font on the page for as long as its window is open, under a name of its own. It is made of its bytes
// and not of an address, so nothing is asked for that the policy of the page forbids; the browser checks
// them as it does those of any page.
import { make } from '../dom';
import { because } from '../errors';
import type { Bytes } from '../source';
import { BOX, fontOf } from './stand-in';

let made = 0;

const faceOf = async (bytes: Bytes): Promise<readonly [name: string, face: FontFace]> => {
  made += 1;
  const name = `look-font-${made}`;
  const face = new FontFace(name, bytes);
  try {
    await face.load();
  } catch {
    throw because('broken');
  }
  return [name, face];
};

export interface Faces {
  /** For `font-family`: the font, and behind it the one of boxes. */
  readonly family: string;
  /** Whether it has a letter, by how wide the browser draws it: for one whose tables do not tell. */
  measure(): (sign: string) => boolean;
  letGo(): void;
}

/**
 * The largest a browser draws. Some round a width to whole pixels, and at 1000 the V of a common font is
 * as wide as the box.
 */
const SIZE = 10_000;

/** Nothing is on the page before it is asked for: a window can be closed while they load. */
export const loadFaces = async (bytes: Bytes): Promise<() => Faces> => {
  const [[name, own], [boxName, box]] = await Promise.all([faceOf(bytes), faceOf(fontOf(BOX))]);
  return () => {
    document.fonts.add(own);
    document.fonts.add(box);
    const family = `${name}, ${boxName}`;
    return {
      family,
      measure: () => {
        const pen = make('canvas').getContext('2d');
        const widthOf = (sign: string): number | undefined => pen?.measureText(sign).width;
        if (pen !== null) pen.font = `${SIZE}px ${boxName}`;
        const missing = widthOf('A');
        if (pen !== null) pen.font = `${SIZE}px ${family}`;
        // Without a pen both are nothing, and so it has none.
        return (sign) => widthOf(sign) !== missing;
      },
      letGo: () => {
        document.fonts.delete(own);
        document.fonts.delete(box);
      },
    };
  };
};
