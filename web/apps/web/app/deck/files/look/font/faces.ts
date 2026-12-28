// A font on the page for as long as its window is open, under a name of its own. It is made of its bytes
// and not of an address, so nothing is asked for that the policy of the page forbids; the browser checks
// them as it does those of any page.
import { make } from '../dom';
import { because } from '../errors';
import type { Bytes } from '../source';
import { isIn, type Runs } from './letters';
import { BOX, fontOf } from './stand-in';

let made = 0;

const faceOf = async (bytes: Bytes, descriptors?: FontFaceDescriptors): Promise<FontFace> => {
  made += 1;
  const face = new FontFace(`look-font-${made}`, bytes, descriptors);
  try {
    await face.load();
  } catch {
    throw because('broken');
  }
  return face;
};

const LAST_CODE = 0x10ffff;
/** Behind it Unicode takes nothing apart. */
const LAST_MADE = 0x2fa1d;

/**
 * All signs but the later parts of those that are made of several. A browser draws a `≠` that a font has
 * not from its `=` and its stroke; kept to these it finds no stroke, and what it draws is there.
 */
const wholeSigns = (): string => {
  const parts = new Set<number>();
  for (let code = 0xc0; code <= LAST_MADE; code += 1) {
    const [, ...later] = String.fromCodePoint(code).normalize('NFD');
    for (const part of later) parts.add(part.codePointAt(0) ?? 0);
  }
  let from = 0;
  const runs: string[] = [];
  for (const part of [...parts, LAST_CODE + 1].toSorted((a, b) => a - b)) {
    if (part > from) runs.push(`U+${from.toString(16)}-${(part - 1).toString(16)}`);
    from = part + 1;
  }
  return runs.join(', ');
};

/**
 * The largest a browser draws. Some round a width to whole pixels, and at 1000 the V of a common font is
 * as wide as the box.
 */
const SIZE = 10_000;

const widthIn = (family: string): ((sign: string) => number | undefined) => {
  const pen = make('canvas').getContext('2d');
  if (pen !== null) pen.font = `${SIZE}px ${family}`;
  return (sign) => pen?.measureText(sign).width;
};

export interface Faces {
  /** For `font-family`: the font, and behind it the one of boxes. */
  readonly family: string;
  /** Whether it has a letter: by its tables, or by how wide the browser draws it if they do not tell. */
  readonly has: (sign: string) => boolean;
  letGo(): void;
}

/** `whole` is the same font, kept to `wholeSigns`. */
const measured = (own: string, whole: string, box: string): Faces['has'] => {
  const drawn = widthIn(`${own}, ${box}`);
  const drawnWhole = widthIn(`${whole}, ${box}`);
  const missing = widthIn(box);
  return (sign) => {
    // A mark alone stands on a circle, which is a box as well: how wide that is tells nothing of it.
    if (/\p{M}/u.test(sign)) return true;
    const isMade = sign.normalize('NFD') !== sign;
    // Without a pen both are nothing, and so it has none.
    return (isMade ? drawnWhole : drawn)(sign) !== missing(sign);
  };
};

/** Nothing is on the page before it is asked for: a window can be closed while they load. */
export const loadFaces = async (bytes: Bytes, runs: Runs | undefined): Promise<() => Faces> => {
  const [own, box] = await Promise.all([faceOf(bytes), faceOf(fontOf(BOX))]);
  const faces = [own, box];
  // Opened once more, which takes half a second for the largest: only where its tables do not tell.
  if (runs === undefined) faces.push(await faceOf(bytes, { unicodeRange: wholeSigns() }));
  const [, , whole = own] = faces;
  return () => {
    for (const face of faces) document.fonts.add(face);
    return {
      family: `${own.family}, ${box.family}`,
      has:
        runs === undefined
          ? measured(own.family, whole.family, box.family)
          : (sign) => isIn(runs, sign.codePointAt(0) ?? 0),
      letGo: () => {
        for (const face of faces) document.fonts.delete(face);
      },
    };
  };
};
