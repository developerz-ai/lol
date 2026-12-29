// Two rules on C++ source, for what GCC compiles wrong in a coroutine and no warning names.
//
// 1. No structured binding is made of a co_await in one statement. GCC 15 and the first 16 (Alpine's
//    GCC 15 builds the release) destroy a value that was never made when the awaited work throws, or
//    the coroutine is destroyed while it waits. First the value, then its names, is right everywhere.
// 2. In a full expression with a co_await, what a `?`, `&&` or `||` guards is a name, a member or a
//    literal. GCC 13 to 16 make any other value of the expression first, a co_await's like that of
//    `p->name() + "x"`, and ask the condition then, at every -O. What is guarded may hold a co_await,
//    and make values, only where GCC turns the condition into statements: in `if (a && co_await b())`,
//    `const bool x = a && co_await b();` and `const auto x = a ? co_await b() : c;`, for the
//    variable's own type may need one more value (`const std::optional<T> x = a ? co_await b() : c;`).

/** What joins a line to the next, before anything else is read: C++23 lets blanks follow it. */
const SPLICE = /\\[^\S\n]*\n/g;

/** Directives but for a macro's text; comments, then raw strings, strings and characters; 1'000 is a
 * number. */
const NOT_CODE =
  /^[^\S\n]*#(?![^\S\n]*define\b)[^\n]*|\/\/[^\n]*|\/\*[\s\S]*?\*\/|(?<!\w)(?:u8|[uUL])?R"([^()\\\s]{0,16})\([\s\S]*?\)\1"|"(?:\\.|[^"\\\n])*"|(?<![\da-fA-F])'(?:\\.|[^'\\\n])*'/gm;

/** As long as it was, with its line ends: what follows keeps its place and its line. */
const blank = (found: string): string => found.replace(/[^\n]/g, ' ');

/** A full expression, or what stands in one bracket of it. */
interface Level {
  /** The bracket, with the word before it: `if(`, `take(`, `[`; `{` for a block's statement. */
  readonly bracket: string;
  /** Where its text begins in the code. */
  readonly at: number;
  /** As in the code, but the brackets in it hold nothing, save the word co_await where one stands
   * in them. */
  text: string;
  /** Whether a co_await stands in it. */
  waits: boolean;
  /** All levels of the full expression, the outermost first. */
  readonly whole: Level[];
}

const MARK = /[;()[\]{}]|\bco_await\b/g;
/** The brackets that hold full expressions of their own, as a block does. */
const CONTROL = /^(?:if|constexpr|while|for|switch)\($/;
/** The formatter sets a blank before a block's brace, and before a value's only after these. */
const VALUE = /(?:[=,]|\b(?:co_)?return)$/;
/** After a block's brace; after a lambda's the line goes on, or an operator. */
const NEXT_STATEMENT = /[^\S\n]*\n\s*[\w*(~]/y;

/** Each full expression that waits; a lambda's statements apart from the one it stands in. */
function expressions(code: string): Level[][] {
  const out: Level[][] = [];
  const start = (bracket: string, at: number, whole: Level[] = []): Level => {
    const level = { bracket, at, text: '', waits: false, whole };
    if (whole.push(level) === 1) out.push(whole);
    return level;
  };
  let level = start('{', 0);
  const outer: Level[] = [];
  for (const { 0: mark, index } of code.matchAll(MARK)) {
    level.text += code.slice(level.at + level.text.length, index);
    if (mark === 'co_await') {
      level.waits = true;
    } else if (mark === ';') {
      level = start(level.bracket, index + 1);
    } else if ('([{'.includes(mark)) {
      const { at, whole, bracket } = level;
      const ahead = code.slice(Math.max(at, index - 80), index);
      const before = ahead.trimEnd();
      const word = /\w*$/.exec(before)?.[0] ?? '';
      const named = `${word === '' && bracket === 'co_await(' ? 'co_await' : word}${mark}`;
      const isBlock =
        mark === '{' && (before === '' ? bracket === '{' : before !== ahead && !VALUE.test(before));
      outer.push(level);
      level = isBlock
        ? start('{', index + 1)
        : start(named, index + 1, CONTROL.test(named) ? undefined : whole);
    } else {
      const inner = level;
      level = outer.pop() ?? start('{', index + 1);
      NEXT_STATEMENT.lastIndex = index + 1;
      if (mark === '}' && level.bracket === '{' && NEXT_STATEMENT.test(code)) {
        level = start('{', index + 1);
        continue;
      }
      const waits = inner.waits && inner.whole === level.whole;
      level.waits ||= waits;
      level.text += `${code[level.at + level.text.length] ?? ''}${waits ? 'co_await' : ''}`;
      level.text = `${level.text.padEnd(index - level.at)}${mark}`;
    }
  }
  level.text += code.slice(level.at + level.text.length);
  return out.filter(([outermost]) => outermost?.waits);
}

const AWAITS = /\bco_await\b/;
/** `auto const& [a, b] =`, `{` or `(`, its names blank. */
const BINDING = /\bauto(?:\s+(?:const|volatile))*\s*&{0,2}\s*\[\s*\]\s*[={(]/;
/** `const auto x =`, `bool x =`: a new variable, its type in group 1. */
const NEW_VALUE = /^\s*(?:const\s+)?(auto|bool)\s+(?:const\s+)?\w+\s*=(?!=)/;
const ASSIGNS = /[^=!<>]=(?!=)/g;
/** `x`, `!a.b`, `&x->y`, `'c'`, `"text"`: nothing is made for it. */
const PLAIN = /^\s*[!*&~-]*(?:[\w.:']|->)*\s*$/;
/** `?`, its `:`, `&&` and `||`: the formatter sets no blank before the `&&` of a type. */
const CONDITION = /\?|(?<!:):(?!:)|(?<=\s)(?:&&|\|\|)(?=\s)/g;

interface Condition {
  readonly mark: '?' | '&&' | '||';
  /** What is asked, and what that guards: one part, or the two of a `?`. */
  readonly asked: string;
  readonly guarded: readonly string[];
}

/** The outermost condition in `text`. */
function outermost(text: string): Condition | undefined {
  const marks = [...text.matchAll(CONDITION)].map(({ 0: mark, index }) => ({ mark, index }));
  type Mark = (typeof marks)[number] | undefined;
  const between = (after: Mark, until?: Mark): string =>
    text.slice(after === undefined ? 0 : after.index + after.mark.length, until?.index);
  const first = marks.findIndex(({ mark }) => mark === '?');
  if (first >= 0) {
    let open = 0;
    const colon = marks.find(({ mark }, i) => {
      if (i >= first && mark === '?') open++;
      return i > first && mark === ':' && --open === 0;
    });
    const question = marks[first];
    // Without its `:` a comma has cut it, a template's: then it is not plain.
    const guarded =
      colon === undefined ? [`${between(question)}()`] : [between(question, colon), between(colon)];
    return { mark: '?', asked: between(undefined, question), guarded };
  }
  for (const mark of ['||', '&&'] as const) {
    const last = marks.findLast((one) => one.mark === mark);
    if (last !== undefined)
      return { mark, asked: between(undefined, last), guarded: [between(last)] };
  }
  return undefined;
}

/**
 * Whether GCC asks each condition in `text` before it makes what that guards. `becomes`: what the
 * whole of it is turned into statements for, a new `auto` or a truth value; undefined when it is not.
 */
function isAsked(text: string, becomes?: 'auto' | 'bool'): boolean {
  const condition = outermost(text);
  if (condition === undefined) return true;
  const { mark, asked, guarded } = condition;
  const waiting = guarded.filter((part) => AWAITS.test(part));
  if (waiting.length === 0)
    return (
      isAsked(asked) &&
      guarded.every((part) => part.split(CONDITION).every((one) => PLAIN.test(one)))
    );
  // `a && b && c` is asked link by link, `a || b || c` is not.
  if (mark !== '?')
    return (
      becomes !== undefined &&
      isAsked(asked, mark === '&&' ? becomes : undefined) &&
      isAsked(guarded[0] ?? '', 'bool')
    );
  // The part that waits is a value: a name's, as `*co_await b()`, is copied, and that is too late.
  return (
    becomes === 'auto' &&
    !AWAITS.test(asked) &&
    [asked, ...guarded].every((part) => waiting.includes(part) || isAsked(part)) &&
    waiting.every(
      (part) => isAsked(part, 'bool') && /(?:^\s*co_await\b|\s(?:&&|\|\|)\s)[^?]*$/.test(part),
    )
  );
}

const BOUND =
  'GCC 15 miscompiles `auto [a, b] = co_await …`: write `auto awaited = co_await …; auto& [a, b] = awaited;`';
const SPELLED = 'write `&&`, `||` and `!`: a condition beside a co_await is looked for by its sign';
const EAGER =
  'GCC may ask this condition too late, beside a co_await: take it into a variable before the statement';

interface Finding {
  readonly index: number;
  readonly why: string;
}

/** What is wrong in a full expression that holds a co_await: at most one finding of each rule. */
function wrongIn(whole: readonly Level[]): Finding[] {
  const out: Finding[] = [];
  for (const { at, text } of whole) {
    const binding = BINDING.exec(text);
    if (binding !== null && AWAITS.test(text.slice(binding.index)))
      out.push({ index: at + binding.index, why: BOUND });
  }
  for (const { at, bracket, text } of whole) {
    const assigns = text.match(ASSIGNS)?.length ?? 0;
    const becomes =
      assigns === 1 && ['{', 'if('].includes(bracket)
        ? (NEW_VALUE.exec(text)?.[1] as 'auto' | 'bool' | undefined)
        : assigns === 0 && bracket === 'if('
          ? 'bool'
          : undefined;
    // Asio's `co_await (a() || b())` is a call of its operators, and guards nothing.
    const values = bracket === 'co_await(' ? text.replace(/&&|\|\|/g, ',,') : text;
    let from = 0;
    for (const value of values.split(',')) {
      if (!isAsked(value, becomes)) {
        out.push({ index: at + from + value.search(/\?|\s&&\s|\s\|\|\s/), why: EAGER });
        return out;
      }
      from += value.length + 1;
    }
  }
  return out;
}

/** One `file:line: what to write` per co_await that GCC compiles wrong, sorted by file. */
export function wrongAwaits(sources: ReadonlyMap<string, string>): string[] {
  const out: string[] = [];
  for (const [file, text] of [...sources].sort(([a], [b]) => (a < b ? -1 : 1))) {
    if (!text.includes('co_')) continue;
    const pieces = text.split(SPLICE);
    const code = pieces.join('').replace(NOT_CODE, blank);
    const spelled = [...code.matchAll(/\b(?:and|or|not)\b/g)];
    const found = expressions(code)
      .flatMap(wrongIn)
      .concat(spelled.map(({ index }) => ({ index, why: SPELLED })))
      .sort((a, b) => a.index - b.index);
    // The line of a place: the line ends before it, those of joined lines too.
    let line = 1;
    let counted = 0;
    let joined = 0;
    let end = pieces[0]?.length ?? 0; // of the pieces up to `joined`, in `code`
    for (const { index, why } of found) {
      for (; counted < index; counted++) if (code.charCodeAt(counted) === 10) line++;
      for (; joined + 1 < pieces.length && end <= index; end += pieces[joined]?.length ?? 0) {
        joined++;
      }
      out.push(`${file}:${line + joined}: ${why} (scripts/lib/awaited.ts)`);
    }
  }
  return out;
}
