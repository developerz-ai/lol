// What a program printed, as a terminal shows it in the end: without its colours, and of a line that
// it wrote over from the start, as a bar that grows does a hundred times, what stood there last.
import { countOf } from '../scan';
import { clean } from './clean';

// Colours and moves; the title of a window or an address up to its end; the short ones.
const CODES =
  // biome-ignore lint/suspicious/noControlCharactersInRegex: these are the ones to take out
  /(?:\x1b\[|\x9b)[0-?]*[ -/]*[@-~]|\x1b\][^\x07\x1b]*(?:\x07|\x1b\\)|\x1b[ -/]*[0-~]/g;
const RETURN = 13;
/** So many letters are looked at for each that may be shown: the others are colours, or written over. */
const LOOKED = 20;
/** What stood on a line for a moment is as much work as so many letters, however short it is. */
const MOMENT = 20;

export interface Printed {
  readonly text: string;
  readonly isAll: boolean;
  /** In all of it. */
  readonly lines: number;
  /** Letters that were gone through to find it. */
  readonly looked: number;
}

/** What stood last on one line; when that is not found within `most` letters it is not all. */
const lastOn = (line: string, most: number): Omit<Printed, 'lines'> => {
  let looked = 0;
  for (let end = line.length; ; ) {
    // Many of them in a row are as good as one.
    while (line.charCodeAt(end - 1) === RETURN) end -= 1;
    if (end === 0) return { text: '', isAll: true, looked };
    const from = line.lastIndexOf('\r', end - 1) + 1;
    const piece = line.slice(from, Math.min(end, from + Math.max(0, most - looked)));
    const isAll = piece.length === end - from;
    looked += piece.length + MOMENT;
    const text = clean(piece.replace(CODES, ''));
    if (text !== '' || !isAll) return { text, isAll, looked };
    end = from;
  }
};

/** Its first lines: so many, and no more letters than that. */
export const printed = (whole: string, mostLines: number, mostLetters: number): Printed => {
  const text = whole.trimEnd();
  const lines: string[] = [];
  let room = mostLetters;
  let looked = 0;
  let isCut = false;
  let at = 0;
  while (at <= text.length && lines.length < mostLines && room > 0 && !isCut) {
    const next = text.indexOf('\n', at);
    const end = next < 0 ? text.length : next;
    const line = lastOn(text.slice(at, end), LOOKED * mostLetters - looked);
    looked += line.looked;
    isCut = !line.isAll || line.text.length > room;
    lines.push(line.text.slice(0, room));
    room -= line.text.length + 1;
    at = end + 1;
  }
  return {
    text: lines.join('\n'),
    isAll: at > text.length && !isCut,
    lines: countOf(text, '\n') + 1,
    looked,
  };
};
