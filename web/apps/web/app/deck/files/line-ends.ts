// A text field knows one end of a line, a file may have another, and a mark before its first letter.
// What is shown and saved again differs from the file only where somebody typed.

export type Ends = '\n' | '\r\n';

/** Some programs put it on top of a text to say that it is UTF-8. It is not seen, and is no letter. */
const MARK = '\ufeff';

/** A text as a field has it, and what makes the file of it. */
export interface Shown<E = Ends> {
  readonly text: string;
  /** `null`: it has both, and a save would change lines nobody touched. */
  readonly ends: E;
  /** It begins with the mark. */
  readonly isMarked?: true | undefined;
}

const plain = (text: string): string => text.replace(/\r\n?/g, '\n');
const withEnds = (text: string, ends: Ends): string =>
  ends === '\n' ? text : text.replaceAll('\n', ends);

export const writtenAs = ({ text, ends, isMarked }: Shown): string =>
  (isMarked === true ? MARK : '') + withEnds(text, ends);

export const readText = (whole: string): Shown<Ends | null> => {
  const isMarked = whole.startsWith(MARK);
  const own = isMarked ? whole.slice(MARK.length) : whole;
  const text = plain(own);
  const ends = (['\n', '\r\n'] as const).find((each) => withEnds(text, each) === own);
  return { text, ends: ends ?? null, ...(isMarked && { isMarked }) };
};
