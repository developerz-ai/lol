// The text of a file as lines of coloured pieces. Put together again they are the text, whatever
// is in it: a colour may be wrong, a letter may not.
import { kindOf } from './kinds';
import { type Language, type LanguageName, languageOf, type Paint } from './languages';

export type Piece = readonly [paint: Paint | undefined, text: string];
export type PaintedLine = readonly Piece[];

/**
 * A line longer than this is packed for a machine. It gets no colours: nobody reads it, and what
 * looks around a word would look along all of it, for each word.
 */
const LONG = /^[^\n]{2001,}/gm;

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

function* wordsOf(text: string, name: LanguageName): Generator<Piece> {
  const rules = rulesOf(name);
  let at = 0;
  for (const found of text.matchAll(rules.all)) {
    const [whole, ...groups] = found;
    if (found.index > at) yield [undefined, text.slice(at, found.index)];
    at = found.index + whole.length;
    const which = groups.findIndex((group) => group !== undefined);
    yield [rules.paints[which] ?? wordPaint(rules, whole, text, found.index), whole];
  }
  if (at < text.length) yield [undefined, text.slice(at)];
}

function* piecesOf(text: string, name: LanguageName): Generator<Piece> {
  let at = 0;
  for (const { 0: long, index } of text.matchAll(LONG)) {
    yield* wordsOf(text.slice(at, index), name);
    yield [undefined, long];
    at = index + long.length;
  }
  yield* wordsOf(text.slice(at), name);
}

/** The first line of a piece of code, or its last: how it is marked, and in which language it is. */
const FENCE = /^[ \t]*(`{3,}|~{3,})[ \t]*([\w+#.-]*)/;
/** A line with more than this on it is none. */
const FENCE_MOST = 200;

/** The code in a page of Markdown has the colours of its own language. */
function* withFences(text: string): Generator<Piece> {
  /** Where the text begins that is not told yet. */
  let from = 0;
  let inside: { readonly mark: string; readonly language: LanguageName | undefined } | undefined;
  const told = (to: number): Iterable<Piece> => {
    const part = text.slice(from, to);
    if (inside === undefined) return piecesOf(part, 'markdown');
    return inside.language === undefined ? [[undefined, part]] : piecesOf(part, inside.language);
  };
  for (let at = 0, next = 0; at < text.length; at = next) {
    const end = text.indexOf('\n', at);
    next = end < 0 ? text.length : end + 1;
    if (next - at > FENCE_MOST) continue;
    const line = text.slice(at, next);
    const [, mark, word = ''] = FENCE.exec(line) ?? [];
    if (mark === undefined || (inside !== undefined && line.trim() !== inside.mark)) continue;
    yield* told(at);
    yield ['comment', line];
    const language = kindOf(`a.${word}`).language ?? kindOf(word).language;
    inside = inside === undefined ? { mark, language } : undefined;
    from = next;
  }
  yield* told(text.length);
}

/** Without a language, as it is. */
export const paint = (text: string, name: LanguageName | undefined): readonly PaintedLine[] => {
  const lines: [Paint | undefined, string][][] = [[]];
  const pieces =
    name === undefined
      ? [[undefined, text] as const]
      : name === 'markdown'
        ? withFences(text)
        : piecesOf(text, name);
  for (const [colour, words] of pieces) {
    const own = colour === 'plain' ? undefined : colour;
    for (const [n, part] of words.split('\n').entries()) {
      if (n > 0) lines.push([]);
      if (part === '') continue;
      const line = lines.at(-1);
      const last = line?.at(-1);
      // Fewer pieces are fewer elements on the page.
      if (last !== undefined && last[0] === own) last[1] += part;
      else line?.push([own, part]);
    }
  }
  return lines;
};
