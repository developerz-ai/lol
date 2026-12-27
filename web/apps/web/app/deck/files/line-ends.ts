// A text field knows one end of a line, a file may have another. What is shown and saved again
// differs from the file only where somebody typed.

export type Ends = '\n' | '\r\n';

const shown = (text: string): string => text.replace(/\r\n?/g, '\n');
export const withEnds = (text: string, ends: Ends): string =>
  ends === '\n' ? text : text.replaceAll('\n', ends);

/** `null` for `ends`: it has both, and a save would change lines nobody touched. */
export const readText = (text: string): { readonly text: string; readonly ends: Ends | null } => {
  const plain = shown(text);
  const ends = (['\n', '\r\n'] as const).find((each) => withEnds(plain, each) === text);
  return { text: plain, ends: ends ?? null };
};
