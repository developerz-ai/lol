// What a program printed, as a terminal shows it in the end: without its colours, and of a line that
// it wrote over from the start, as a bar that grows does a hundred times, what stood there last.
import { asSeen } from '../../../parts/from-relay';
import { countOf } from '../scan';

// Colours and moves; the title of a window or an address up to its end; the short ones.
const CODES =
  // biome-ignore lint/suspicious/noControlCharactersInRegex: these are the ones to take out
  /(?:\x1b\[|\x9b)[0-?]*[ -/]*[@-~]|\x1b\][^\x07\x1b]*(?:\x07|\x1b\\)|\x1b[ -/]*[0-~]/g;

const lastOn = (line: string): string => {
  for (let end = line.length; end > 0; ) {
    const from = line.lastIndexOf('\r', end - 1);
    const words = asSeen(line.slice(from + 1, end).replace(CODES, ''));
    if (words !== '') return words;
    end = from;
  }
  return '';
};

export interface Printed {
  readonly text: string;
  readonly isAll: boolean;
  /** In all of it. */
  readonly lines: number;
}

/** Its first lines: so many, and no more letters than that. */
export const printed = (whole: string, mostLines: number, mostLetters: number): Printed => {
  const text = whole.trimEnd();
  const lines: string[] = [];
  let room = mostLetters;
  let isCut = false;
  let at = 0;
  while (at <= text.length && lines.length < mostLines && room > 0) {
    const next = text.indexOf('\n', at);
    const end = next < 0 ? text.length : next;
    const line = lastOn(text.slice(at, end));
    isCut = line.length > room;
    lines.push(line.slice(0, room));
    room -= line.length + 1;
    at = end + 1;
  }
  return {
    text: lines.join('\n'),
    isAll: at > text.length && !isCut,
    lines: countOf(text, '\n') + 1,
  };
};
