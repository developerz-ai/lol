// What a key does to the text, for the keys an editor is expected to know. Each of these answers with
// one piece to put in, so that one undo takes it back, and with what is marked then.
import type { LanguageName } from '../languages';

/** What is marked, or where the caret stands: then both are the same. */
export interface Marked {
  readonly from: number;
  readonly to: number;
}

/** `text` comes in place of what is from `from` to `to`. */
export interface Edit extends Marked {
  readonly text: string;
  readonly select: Marked;
}

/** What one level is further in than the one around it. */
export type Step = string;

const TABS: ReadonlySet<LanguageName | undefined> = new Set(['go', 'make']);
const FOUR: ReadonlySet<LanguageName | undefined> = new Set(['python', 'rust', 'php', 'curly']);

/** So many lines tell what a file uses. */
const MOST_GUESSED = 2000;

/** As the file has it; one that has none yet gets what its language is written with. */
export const stepOf = (text: string, language: LanguageName | undefined): Step => {
  const counts = new Map<Step, number>();
  let before = 0;
  for (const line of text.split('\n', MOST_GUESSED)) {
    const blank = /^[ \t]*/.exec(line)?.[0] ?? '';
    if (blank.length === line.length) continue;
    const width = blank.startsWith('\t') ? 0 : blank.length;
    const step = blank.startsWith('\t') ? '\t' : ' '.repeat(Math.max(0, width - before));
    // One space is that of ` * ` in a comment, and more than eight are for looks.
    if (step === '\t' || (step.length > 1 && step.length < 9)) {
      counts.set(step, (counts.get(step) ?? 0) + 1);
    }
    before = width;
  }
  const [most] = [...counts].sort(([, one], [, other]) => other - one);
  if (most !== undefined) return most[0];
  return TABS.has(language) ? '\t' : ' '.repeat(FOUR.has(language) ? 4 : 2);
};

const startOf = (text: string, at: number): number =>
  // From before the text on it would look at the first sign of it all the same.
  at === 0 ? 0 : text.lastIndexOf('\n', at - 1) + 1;
const endOf = (text: string, at: number): number => {
  const end = text.indexOf('\n', at);
  return end < 0 ? text.length : end;
};

/** The whole lines somebody means: not the last one when no more than its beginning is marked. */
const blockOf = (text: string, { from, to }: Marked): Marked => {
  const last = to > from && startOf(text, to) === to ? to - 1 : to;
  return { from: startOf(text, from), to: endOf(text, last) };
};

/** What becomes of a line: `put` comes in place of the `cut` signs at `at`; the end of it as well. */
interface Turn {
  readonly at: number;
  readonly cut: number;
  readonly put: string;
  readonly end?: { readonly cut: number; readonly put: string };
}

const turned = (line: string, { at, cut, put, end }: Turn): string =>
  line.slice(0, at) + put + line.slice(at + cut, line.length - (end?.cut ?? 0)) + (end?.put ?? '');

/** Each line that is meant anew. The caret, and what is marked, stay at their words. */
const byLine = (text: string, marked: Marked, change: (line: string) => Turn): Edit | undefined => {
  const block = blockOf(text, marked);
  let { from, to } = marked;
  let was = block.from;
  let now = block.from;
  const lines = text.slice(block.from, block.to).split('\n');
  const next = lines.map((line) => {
    const turn = change(line);
    const own = turned(line, turn);
    const placeOf = (place: number, isAfter: boolean): number => {
      const column = place - was;
      if (column < turn.at || (column === turn.at && !isAfter)) return now + column;
      const least = turn.at + turn.put.length;
      return now + Math.min(own.length, Math.max(least, column + turn.put.length - turn.cut));
    };
    const isIn = (place: number): boolean => place >= was && place <= was + line.length;
    // What is marked from the first sign of a line on has what is put there in it.
    if (isIn(marked.from)) from = placeOf(marked.from, marked.from === marked.to);
    if (isIn(marked.to)) to = placeOf(marked.to, true);
    was += line.length + 1;
    now += own.length + 1;
    return own;
  });
  if (marked.to > block.to) to += now - was;
  if (next.every((line, n) => line === lines[n])) return undefined;
  return { ...block, text: next.join('\n'), select: { from, to } };
};

/** Further in: the lines that are marked, or what comes after the caret, up to the next level. */
export const further = (text: string, marked: Marked, step: Step): Edit => {
  if (marked.from !== marked.to) {
    const turn = (line: string): Turn => ({ at: 0, cut: 0, put: line === '' ? '' : step });
    const edit = byLine(text, marked, turn);
    if (edit !== undefined) return edit;
  }
  const column = marked.from - startOf(text, marked.from);
  const put = step === '\t' ? step : ' '.repeat(step.length - (column % step.length));
  const at = marked.from + put.length;
  return { ...marked, text: put, select: { from: at, to: at } };
};

/** Out by one level: the lines that are marked, or the one of the caret. */
export const back = (text: string, marked: Marked, step: Step): Edit | undefined => {
  const least = step === '\t' ? 2 : step.length;
  return byLine(text, marked, (line) => {
    const blank = /^(?:\t| *)/.exec(line)?.[0] ?? '';
    return { at: 0, cut: blank === '\t' ? 1 : Math.min(blank.length, least), put: '' };
  });
};

const PAIRS: Readonly<Record<string, string>> = { '{': '}', '(': ')', '[': ']' };
/** Where a `:` at the end of a line is one of a sentence. */
const PROSE: ReadonlySet<LanguageName | undefined> = new Set([undefined, 'markdown', 'diff']);

/** A new line as far in as this one, and further after what opens something. */
export const newLine = (
  text: string,
  { from, to }: Marked,
  step: Step,
  language: LanguageName | undefined,
): Edit => {
  const line = text.slice(startOf(text, from), from);
  const blank = /^[ \t]*/.exec(line)?.[0] ?? '';
  const last = line.trimEnd().at(-1) ?? '';
  const isOpen = Object.hasOwn(PAIRS, last) || (last === ':' && !PROSE.has(language));
  const put = `\n${blank}${isOpen ? step : ''}`;
  // Between the two of a pair: the second one gets a line of its own.
  const isPair = to < text.length && PAIRS[last] === text[to];
  const rest = isPair ? `\n${blank}` : '';
  const at = from + put.length;
  return { from, to, text: put + rest, select: { from: at, to: at } };
};

type Signs = readonly [open: string, close: string];

const HASH: Signs = ['#', ''];
const SLASHES: Signs = ['//', ''];
const DASHES: Signs = ['--', ''];
const ANGLES: Signs = ['<!--', '-->'];
const STARS: Signs = ['/*', '*/'];
const SIGNS: Readonly<Record<LanguageName, Signs | undefined>> = {
  ...{ script: SLASHES, json: SLASHES, go: SLASHES, rust: SLASHES, c: SLASHES },
  ...{ curly: SLASHES, php: SLASHES, sql: DASHES, lua: DASHES },
  ...{ settings: HASH, shell: HASH, python: HASH, ruby: HASH, elixir: HASH, docker: HASH },
  ...{ make: HASH, cmake: HASH, graph: HASH },
  ...{ markup: ANGLES, markdown: ANGLES, style: STARS, diff: undefined },
};

/** How a line of this file is taken out of the program and left in the text. */
export const signsOf = (name: string, language: LanguageName | undefined): Signs | undefined => {
  if (language === undefined) return undefined;
  return /\.(?:proto|prisma)$/i.test(name) ? SLASHES : SIGNS[language];
};

const blankOf = (line: string): number => line.length - line.trimStart().length;

/** Out, all the lines that are marked; when each of them is out already, in again. */
export const comment = (text: string, marked: Marked, [open, close]: Signs): Edit | undefined => {
  const block = blockOf(text, marked);
  const lines = text.slice(block.from, block.to).split('\n');
  const full = lines.filter((line) => line.trim() !== '');
  const isBack =
    full.length > 0 &&
    full.every((line) => line.trim().startsWith(open) && line.trimEnd().endsWith(close));
  // One by one: a call takes only so many arguments, and a file can have more lines.
  const least = (full.length > 0 ? full : lines).reduce(
    (most, line) => Math.min(most, blankOf(line)),
    Number.POSITIVE_INFINITY,
  );
  return byLine(text, marked, (line) => {
    // A line with nothing on it is left alone, but not the only one: somebody is about to write.
    if (line.trim() === '' && full.length > 0) return { at: 0, cut: 0, put: '' };
    if (!isBack) {
      const put = `${open} `;
      return { at: least, cut: 0, put, end: { cut: 0, put: close === '' ? '' : ` ${close}` } };
    }
    const at = blankOf(line);
    const cut = open.length + (line[at + open.length] === ' ' ? 1 : 0);
    if (close === '') return { at, cut, put: '' };
    const after = line.length - line.trimEnd().length;
    const space = line.at(-after - close.length - 1) === ' ' ? 1 : 0;
    return { at, cut, put: '', end: { cut: after + close.length + space, put: '' } };
  });
};

/** The lines that are marked change places with the one above, or below. */
export const move = (text: string, marked: Marked, way: 1 | -1): Edit | undefined => {
  const block = blockOf(text, marked);
  if (way < 0 ? block.from === 0 : block.to === text.length) return undefined;
  const from = way < 0 ? startOf(text, block.from - 1) : block.from;
  const to = way < 0 ? block.to : endOf(text, block.to + 1);
  const own = text.slice(block.from, block.to);
  const other = way < 0 ? text.slice(from, block.from - 1) : text.slice(block.to + 1, to);
  const by = way * (other.length + 1);
  return {
    ...{ from, to },
    text: way < 0 ? `${own}\n${other}` : `${other}\n${own}`,
    select: { from: marked.from + by, to: marked.to + by },
  };
};
