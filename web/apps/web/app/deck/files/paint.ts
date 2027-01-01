// The text of a file as lines of coloured pieces. Put together again they are the text, whatever
// is in it: a colour may be wrong, a letter may not. While somebody types, only what the change has
// touched is looked at again: from a line above it where nothing is open, to the first one below it
// that begins as it did before.
import { changeOf } from './edit/change';
import { kindOf } from './kinds';
import { type Language, type LanguageName, languageOf, type Paint } from './languages';

export type Piece = readonly [paint: Paint | undefined, text: string];
export type PaintedLine = readonly Piece[];

const NUMBER = String.raw`\b(?:0[xXbBoO][\da-fA-F_]+|\d[\d_]*(?:\.\d[\d_]*)?(?:[eE][+-]?\d+)?)(?:%|[a-zA-Z]{1,4}\b)?`;

interface Rules {
  readonly all: RegExp;
  readonly paints: readonly Paint[];
  readonly words: ReadonlySet<string>;
  readonly language: Language;
}

const made = new Map<LanguageName, Rules>();

const rulesOf = (name: LanguageName): Rules => {
  const known = made.get(name);
  if (known !== undefined) return known;
  const language = languageOf(name);
  const parts: readonly (readonly [Paint, string])[] = [
    ...(language.comment === undefined ? [] : [['comment', language.comment] as const]),
    ...(language.string === undefined ? [] : [['string', language.string] as const]),
    ...(language.extra ?? []),
    ['number', NUMBER],
  ];
  const word = String.raw`[\p{L}_][\p{L}\d_${language.wordChars ?? ''}]*|[${language.wordChars ?? '$'}]+[\p{L}\d_]*`;
  const rules: Rules = {
    // The last one is a word, and takes it whole: nothing inside it is looked at again.
    all: new RegExp([...parts.map(([, source]) => `(${source})`), `(${word})`].join('|'), 'gmu'),
    paints: parts.map(([paint]) => paint),
    words: new Set((language.words ?? '').split(' ')),
    language,
  };
  made.set(name, rules);
  return rules;
};

const wordPaint = (rules: Rules, word: string, text: string, at: number): Paint | undefined => {
  // `props.type` is a name of somebody's, whatever `type` is else; after `...` begins a new word.
  const isPart = text[at - 1] === '.' && text[at - 2] !== '.';
  const next = text[at + word.length];
  if (!isPart && rules.words.has(rules.language.anyCase === true ? word.toLowerCase() : word)) {
    return 'keyword';
  }
  if (rules.language.plainNames === true) return undefined;
  if (next === '(') return 'call';
  if (/^\p{Lu}[\p{Lu}\d_]+$/u.test(word)) return 'number'; // a constant
  return /^\p{Lu}/u.test(word) ? 'type' : undefined;
};

/** The code in a page of Markdown: how its first line marks it, and in which language it is. */
interface Fence {
  readonly mark: string;
  readonly language: LanguageName | undefined;
}

/** A line begins, and nothing that began before it is still open: from here one can begin anew. */
interface Clean {
  readonly fence: Fence | undefined;
  /** What stands before it is painted by itself: a pattern does not look back at it. */
  readonly isFirst: boolean;
}

/** A piece of the text that is painted by itself. */
interface Run {
  readonly from: number;
  readonly to: number;
  /** Without one it is of one colour, or of none. */
  readonly language?: LanguageName | undefined;
  readonly paint?: Paint | undefined;
  /** What it stands in. */
  readonly fence: Fence | undefined;
}

/**
 * A line longer than this is packed for a machine. It gets no colours: nobody reads it, and what
 * looks around a word would look along all of it, for each word.
 */
const LONG = String.raw`[^\n]{2001,}`;
/** The first line of a piece of code, or its last: how it is marked, and in which language it is. */
const FENCE = String.raw`[ \t]*(\`{3,}|~{3,})[ \t]*([\w+#.-]*)[^\n]*\n?`;
/** A line with more than this on it is none. */
const FENCE_MOST = 200;

const EDGE = new RegExp(`^${LONG}`, 'gm');
const EDGE_OR_FENCE = new RegExp(`^(?:${LONG}|${FENCE})`, 'gm');

/** The rest of the text, from `at` on, where a line begins. */
function* runsOf(
  text: string,
  name: LanguageName | undefined,
  at: number,
  begin: Fence | undefined,
): Generator<Run> {
  let from = at;
  let fence = begin;
  const wordsTo = (to: number): Run => {
    const language = fence === undefined ? name : fence.language;
    return { from, to, language, fence };
  };
  const edge = name === 'markdown' ? EDGE_OR_FENCE : EDGE;
  edge.lastIndex = at;
  for (const { 0: line, 1: mark, 2: word = '', index } of text.matchAll(edge)) {
    const to = index + line.length;
    if (mark === undefined) {
      yield wordsTo(index);
      yield { from: index, to, fence };
    } else {
      const isOther = fence !== undefined && line.trim() !== fence.mark;
      if (line.length > FENCE_MOST || isOther) continue;
      yield wordsTo(index);
      yield { from: index, to, paint: 'comment', fence };
      const language = kindOf(`a.${word}`).language ?? kindOf(word).language;
      fence = fence === undefined ? { mark, language } : undefined;
    }
    from = to;
  }
  yield wordsTo(text.length);
}

/** What is known of each line: its pieces, where it begins, and how. */
interface Rows {
  readonly lines: readonly PaintedLine[];
  readonly starts: readonly number[];
  /** `undefined`: in the middle of a comment or a text that began above it. */
  readonly cleans: readonly (Clean | undefined)[];
}

export interface Painted extends Rows {
  readonly text: string;
  readonly name: LanguageName | undefined;
}

/** The last one that begins at `at` or before it. */
export const lineAt = (starts: readonly number[], at: number): number => {
  let low = 0;
  let high = starts.length - 1;
  while (low < high) {
    const middle = Math.ceil((low + high) / 2);
    if ((starts[middle] ?? 0) <= at) low = middle;
    else high = middle - 1;
  }
  return low;
};

/** The lines from `at` on, up to the first one of which `isKnown` says that the rest is, too. */
const rowsFrom = (
  text: string,
  name: LanguageName | undefined,
  at: number,
  begin: Clean,
  isKnown: (start: number, clean: Clean) => boolean,
): Rows => {
  let line: [Paint | undefined, string][] = [];
  const lines = [line];
  const starts = [at];
  const cleans: (Clean | undefined)[] = [begin];
  /** Of the last line. Answers whether that is one too many. */
  const isOver = (clean: Clean): boolean => {
    cleans[cleans.length - 1] = clean;
    return starts.length > 1 && isKnown(starts.at(-1) ?? at, clean);
  };
  const above = (): Rows => ({
    lines: lines.slice(0, -1),
    starts: starts.slice(0, -1),
    cleans: cleans.slice(0, -1),
  });
  for (const run of runsOf(text, name, at, begin.fence)) {
    const { from, to, fence } = run;
    const isFirst = from === at ? begin.isFirst : true;
    // A run may begin behind a long line, where no line does.
    if (starts.at(-1) === from && isOver({ fence, isFirst })) return above();
    const inside: Clean = { fence, isFirst: false };
    /** `isWhole`: nothing begins anew within these words. */
    const put = (paint: Paint | undefined, words: string, start: number, isWhole: boolean) => {
      const own = paint === 'plain' ? undefined : paint;
      for (let begun = 0; ; ) {
        const end = words.indexOf('\n', begun);
        const part = words.slice(begun, end < 0 ? undefined : end);
        const last = line.at(-1);
        // Fewer pieces are fewer elements on the page.
        if (part !== '' && last !== undefined && last[0] === own) last[1] += part;
        else if (part !== '') line.push([own, part]);
        if (end < 0) return false;
        begun = end + 1;
        line = [];
        lines.push(line);
        starts.push(start + begun);
        cleans.push(undefined);
        // Of the one after the last the next run says how it begins.
        const isOpen = (isWhole && begun < words.length) || start + begun === to;
        if (!isOpen && isOver(inside)) return true;
      }
    };
    if (run.language === undefined) {
      if (put(run.paint, text.slice(from, to), from, false)) return above();
      continue;
    }
    const rules = rulesOf(run.language);
    // In the middle of a run a pattern sees that a line has ended there.
    const begun = isFirst ? from : from - 1;
    const words = text.slice(begun, to);
    let seen = from - begun;
    rules.all.lastIndex = seen;
    for (const found of words.matchAll(rules.all)) {
      const [whole, ...groups] = found;
      const { index } = found;
      if (index > seen && put(undefined, words.slice(seen, index), begun + seen, false)) {
        return above();
      }
      const which = groups.findIndex((group) => group !== undefined);
      const paint = rules.paints[which] ?? wordPaint(rules, whole, words, index);
      if (put(paint, whole, begun + index, true)) return above();
      seen = index + whole.length;
    }
    if (put(undefined, words.slice(seen), begun + seen, false)) return above();
  }
  return { lines, starts, cleans };
};

const isSameStart = (one: Clean | undefined, other: Clean): boolean =>
  one !== undefined &&
  one.isFirst === other.isFirst &&
  one.fence?.mark === other.fence?.mark &&
  one.fence?.language === other.fence?.language;

const isSameLine = (one: PaintedLine | undefined, other: PaintedLine): one is PaintedLine =>
  one?.length === other.length &&
  one.every(([paint, words], n) => paint === other[n]?.[0] && words === other[n]?.[1]);

/** `before`: the last one of this file. A line that is as it was is the very same object. */
export const repaint = (
  text: string,
  name: LanguageName | undefined,
  before?: Painted | undefined,
): Painted => {
  if (before === undefined || before.name !== name) {
    const begin = { fence: undefined, isFirst: true };
    return { text, name, ...rowsFrom(text, name, 0, begin, () => false) };
  }
  if (before.text === text) return before;
  const { from, was, now } = changeOf(before.text, text);
  // A pattern may look at what follows on the next line, so the one above is looked at, too.
  let first = Math.max(0, lineAt(before.starts, from) - 1);
  while (first > 0 && before.cleans[first] === undefined) first -= 1;
  let rest = before.lines.length;
  const made = rowsFrom(
    text,
    name,
    before.starts[first] ?? 0,
    before.cleans[first] ?? { fence: undefined, isFirst: true },
    (start, clean) => {
      const at = start - now + was;
      const line = lineAt(before.starts, at);
      if (start < now || before.starts[line] !== at) return false;
      if (!isSameStart(before.cleans[line], clean)) return false;
      rest = line;
      return true;
    },
  );
  const lines = made.lines.map((line, n) => {
    const old = before.lines[first + n];
    return isSameLine(old, line) ? old : line;
  });
  return {
    ...{ text, name },
    lines: [...before.lines.slice(0, first), ...lines, ...before.lines.slice(rest)],
    starts: [
      ...before.starts.slice(0, first),
      ...made.starts,
      ...before.starts.slice(rest).map((start) => start - was + now),
    ],
    cleans: [...before.cleans.slice(0, first), ...made.cleans, ...before.cleans.slice(rest)],
  };
};

/** Without a language, as it is. */
export const paint = (text: string, name: LanguageName | undefined): readonly PaintedLine[] =>
  repaint(text, name).lines;
