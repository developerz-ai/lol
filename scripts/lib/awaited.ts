// Two rules on C++ source, for what GCC compiles wrong in a coroutine and no warning names.
//
// 1. No structured binding is made of a co_await in one statement. GCC 15 and the first 16 (Alpine's
//    GCC 15 builds the release) destroy a value that was never made when the awaited work throws, or
//    the coroutine is destroyed while it waits. First the value, then its names, is right everywhere.
// 2. No co_await stands behind a `?`, `&&` or `||` but in the condition of an `if` or as the first
//    value of a variable. Elsewhere (an assignment, an argument, a loop's condition, a co_return)
//    every GCC up to 16.2 runs it first and asks the condition then, at every -O.

/** What joins a line to the next, before anything else is read: C++23 lets blanks follow it. */
const SPLICE = /\\[^\S\n]*\n/g;

/** Comments, then raw strings, strings and characters; 1'000 is a number. */
const NOT_CODE =
  /\/\/[^\n]*|\/\*[\s\S]*?\*\/|(?<!\w)(?:u8|[uUL])?R"([^()\\\s]{0,16})\([\s\S]*?\)\1"|"(?:\\.|[^"\\\n])*"|(?<![\da-fA-F])'(?:\\.|[^'\\\n])*'/g;

/** As long as it was, with its line ends: what follows keeps its place and its line. */
const blank = (found: string): string => found.replace(/[^\n]/g, ' ');

/** Up to where the value of a structured binding begins: `auto const& [a, b] =`, `{` or `(`. */
const BINDING =
  /\bauto(?:\s+(?:const|volatile))*\s*&{0,2}\s*\[(?:\[\[[^\]]*\]\]|[^\]])*\]\s*(?=[={(])/g;

const TOKEN = /[;{}]|\bco_await\b/g;

/** Whether the value that begins at `from` waits, itself and not in the body of a lambda. */
function awaits(code: string, from: number): boolean {
  let block = { awaits: false, statements: false };
  const outer: (typeof block)[] = [];
  TOKEN.lastIndex = from;
  for (let token = TOKEN.exec(code); token !== null; token = TOKEN.exec(code)) {
    if (token[0] === 'co_await') block.awaits = true;
    else if (token[0] === '{') {
      outer.push(block);
      block = { awaits: false, statements: false };
    } else {
      const around = token[0] === '}' ? outer.pop() : undefined;
      if (around === undefined) {
        if (outer.length === 0) return block.awaits; // the end of the statement
        block.statements = true;
      } else {
        // Braces with a statement in them are a lambda's body; without one, a value's.
        if (block.awaits && !block.statements) around.awaits = true;
        block = around;
      }
    }
  }
  return block.awaits;
}

interface Place {
  /** `if`, `while`, a function's name …: the word before the bracket it stands in; '' for none. */
  readonly head: string;
  /** What stands before it on this level, from the bracket or the statement's begin. */
  readonly before: string;
}

/** The brackets around the place `at`, from the inside out, to the begin of its statement. */
function around(code: string, at: number): Place[] {
  const out: Place[] = [];
  let level = ''; // read backwards
  let isPast = false; // of a `;`: another statement, or an earlier part of an `if (…; …)`
  let depth = 0;
  for (let i = at - 1; i >= 0; i--) {
    const c = code[i] ?? '';
    if (')]}'.includes(c)) {
      // A block's end is a statement's begin; a value's braces go on in the line, or with an operator.
      if (c === '}' && depth === 0 && /^\s*\n\s*[\w*(~]/.test(code.slice(i + 1, i + 200))) break;
      depth++;
    } else if ('([{'.includes(c)) {
      if (depth > 0) {
        depth--;
      } else {
        const ahead = code.slice(Math.max(0, i - 80), i);
        // The formatter sets a blank before a block's brace, and before a value's only after these.
        if (c === '{' && /\s$/.test(ahead) && !/(?:[=,(]|\breturn)\s+$/.test(ahead)) break;
        out.push({ head: /\w*(?=\s*$)/.exec(ahead)?.[0] ?? '', before: level });
        level = '';
        isPast = false;
        continue;
      }
    }
    if (c === ';' && depth === 0) isPast = true;
    else if (depth === 0 && !isPast) level = c + level;
  }
  out.push({ head: '', before: level });
  return out;
}

/** `?`, `&&` or `||` between two values: the formatter sets no blank before the `&&` of a type. */
const CONDITION = /\?|\s(?:&&|\|\|)(?=\s)/;
/** `const auto x = `, `S x = `: a type, a name. */
const FIRST_VALUE =
  /^\s*(?!(?:else|return|co_return|co_yield|case|throw)\b)(?:[\w:]+(?:<[^;]*>)?[\s&*]+)+\w+\s*=[^=]/;

function isEager(code: string, at: number): boolean {
  return around(code, at).some(
    ({ head, before }) =>
      CONDITION.test(before) &&
      head !== 'if' &&
      head !== 'constexpr' &&
      !(head === '' && FIRST_VALUE.test(before)),
  );
}

const BOUND =
  'GCC 15 miscompiles `auto [a, b] = co_await …`: write `auto awaited = co_await …; auto& [a, b] = awaited;`';
const EAGER =
  'GCC runs this co_await whatever its condition says: write an `if`, or make it the first value of a variable';

/** One `file:line: what to write` per co_await that GCC compiles wrong, sorted by file. */
export function wrongAwaits(sources: ReadonlyMap<string, string>): string[] {
  const out: string[] = [];
  for (const [file, text] of [...sources].sort(([a], [b]) => (a < b ? -1 : 1))) {
    if (!text.includes('co_')) continue;
    const pieces = text.split(SPLICE);
    const code = pieces.join('').replace(NOT_CODE, blank);
    const found = [
      ...[...code.matchAll(BINDING)]
        .filter(({ 0: head, index }) => awaits(code, index + head.length))
        .map(({ index }) => ({ index, why: BOUND })),
      ...[...code.matchAll(/\bco_await\b/g)]
        .filter(({ index }) => isEager(code, index))
        .map(({ index }) => ({ index, why: EAGER })),
    ].sort((a, b) => a.index - b.index);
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
