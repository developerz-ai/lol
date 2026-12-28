// A rule on C++ source: no structured binding is made of a co_await in one statement.
//
// GCC 15 and the first 16 compile `auto [a, b] = co_await f();` wrong (Alpine's GCC 15 builds the
// release): when f throws, or the coroutine is destroyed while it waits, they destroy a value that
// was never made. Without optimization that crashes. First the value, then its names, is right with
// every compiler. Their -Wmaybe-uninitialized sees only some of the places.

const BINDING = /\bauto\s*&{0,2}\s*\[[^\]]*\]\s*=[^;{}]*?\bco_await\b/g;

/** One `file:line: what to write` per structured binding of a co_await, sorted. */
export function boundAwaits(sources: ReadonlyMap<string, string>): string[] {
  const out: string[] = [];
  for (const [file, text] of sources) {
    for (const { index } of text.matchAll(BINDING)) {
      const line = text.slice(0, index).split('\n').length;
      out.push(
        `${file}:${line}: GCC 15 miscompiles \`auto [a, b] = co_await …\`: write \`auto awaited = co_await …; auto& [a, b] = awaited;\` (scripts/lib/awaited.ts)`,
      );
    }
  }
  return out.sort();
}
