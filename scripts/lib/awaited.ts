// A rule on C++ source: no structured binding is made of a co_await in one statement.
//
// GCC 15 and the first 16 compile `auto [a, b] = co_await f();` wrong (Alpine's GCC 15 builds the
// release): when f throws, or the coroutine is destroyed while it waits, they destroy a value that
// was never made. Without optimization that crashes. First the value, then its names, is right with
// every compiler. Their -Wmaybe-uninitialized sees only some of the places.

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

/** One `file:line: what to write` per structured binding of a co_await, sorted by file. */
export function boundAwaits(sources: ReadonlyMap<string, string>): string[] {
  const out: string[] = [];
  for (const [file, text] of [...sources].sort(([a], [b]) => (a < b ? -1 : 1))) {
    if (!text.includes('co_')) continue;
    const pieces = text.split(SPLICE);
    const code = pieces.join('').replace(NOT_CODE, blank);
    // The line of a place: the line ends before it, those of joined lines too.
    let line = 1;
    let counted = 0;
    let joined = 0;
    let end = pieces[0]?.length ?? 0; // of the pieces up to `joined`, in `code`
    for (const { 0: head, index } of code.matchAll(BINDING)) {
      if (!awaits(code, index + head.length)) continue;
      for (; counted < index; counted++) if (code.charCodeAt(counted) === 10) line++;
      for (; joined + 1 < pieces.length && end <= index; end += pieces[joined]?.length ?? 0) {
        joined++;
      }
      out.push(
        `${file}:${line + joined}: GCC 15 miscompiles \`auto [a, b] = co_await …\`: write \`auto awaited = co_await …; auto& [a, b] = awaited;\` (scripts/lib/awaited.ts)`,
      );
    }
  }
  return out;
}
