// Where some words are in a file that is open.

/** Of a letter that is on each line there are more than anybody counts. */
export const MOST_HITS = 20_000;

const SIGNS = /[\\^$.*+?()[\]{}|]/g;

/** Where each begins, from the top; one that begins in another is none. */
const beginnings = (text: string, pattern: RegExp): readonly number[] => {
  const all: number[] = [];
  for (const { index } of text.matchAll(pattern)) {
    all.push(index);
    if (all.length === MOST_HITS) break;
  }
  return all;
};

/** `isCase`: capitals count. */
export const hitsOf = (text: string, words: string, isCase: boolean): readonly number[] =>
  words === ''
    ? []
    : beginnings(text, new RegExp(words.replace(SIGNS, String.raw`\$&`), isCase ? 'gu' : 'giu'));

/** The same word, and not where it is a part of another one. */
export const samesOf = (text: string, word: string): readonly number[] =>
  /^[\p{L}\p{N}_$]+$/u.test(word)
    ? beginnings(
        text,
        new RegExp(
          String.raw`(?<![\p{L}\p{N}_$])${word.replaceAll('$', String.raw`\$`)}(?![\p{L}\p{N}_$])`,
          'gu',
        ),
      )
    : [];

/** The first one from there on, else the first of all; `undefined` when there is none. */
export const hitFrom = (hits: readonly number[], at: number): number | undefined => {
  const next = hits.findIndex((hit) => hit >= at);
  if (next >= 0) return next;
  return hits.length === 0 ? undefined : 0;
};

/** What somebody looks for when these words are marked: a piece of one line, or nothing. */
export const wordsFrom = (marked: string): string | undefined =>
  marked.trim() === '' || marked.includes('\n') || marked.length > 200 ? undefined : marked;
