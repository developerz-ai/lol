// From a place in the text to one on the page and back. How far down and to the side it is comes from
// counting: every line is as high as the next, and every sign as wide, or twice that.

/** A tab goes up to the next of these columns; as `tab-size` has it. */
const TAB = 2;
/** Written over two columns: Chinese, Japanese, Korean, and pictures. */
const WIDE =
  /[\u1100-\u115f\u2e80-\u303e\u3041-\ua4cf\uac00-\ud7a3\uf900-\ufaff\ufe30-\ufe6f\uff00-\uff60\uffe0-\uffe6\u{1f300}-\u{1faff}\u{20000}-\u{3fffd}]/u;
/** Drawn on the sign before it. */
const NONE = /\p{Mn}|\p{Me}|\p{Cf}/u;
const PLAIN = /^[ -~]*$/;

export const columnsOf = (line: string): number => {
  if (PLAIN.test(line)) return line.length;
  let columns = 0;
  for (const sign of line) {
    if (sign === '\t') columns += TAB - (columns % TAB);
    else if (WIDE.test(sign)) columns += 2;
    else if (!NONE.test(sign)) columns += 1;
  }
  return columns;
};

/** The least one has to scroll by, so that what is from `from` to `to` is between the edges. */
export const nudge = (from: number, to: number, first: number, last: number): number => {
  if (from < first) return from - first;
  return to > last ? Math.min(to - last, from - first) : 0;
};

/** The text of a part of the page, one node after the other. */
function* textsIn(within: Node): Generator<Text> {
  const walk = document.createTreeWalker(within, NodeFilter.SHOW_TEXT);
  while (walk.nextNode() !== null) yield walk.currentNode as Text;
}

export interface Span {
  readonly from: number;
  readonly to: number;
}

/** On the page, for each of these pieces of what `within` says; they are in order and apart. */
export const rangesIn = (within: Node, spans: readonly Span[]): readonly StaticRange[] => {
  const ranges: StaticRange[] = [];
  let next = 0;
  let begin: Place | undefined;
  let seen = 0;
  for (const node of textsIn(within)) {
    const end = seen + node.length;
    for (let span = spans[next]; span !== undefined; span = spans[next]) {
      if (begin === undefined) {
        // The end of one node is the beginning of the next one: there it is.
        if (span.from >= end) break;
        begin = { node, at: span.from - seen };
      }
      if (span.to > end) break;
      ranges.push(
        new StaticRange({
          ...{ startContainer: begin.node, startOffset: begin.at },
          ...{ endContainer: node, endOffset: span.to - seen },
        }),
      );
      begin = undefined;
      next += 1;
    }
    seen = end;
  }
  return ranges;
};

export interface Place {
  readonly node: Text;
  readonly at: number;
}

/** Where on the page that much of what `within` says stands before it. */
export const placeIn = (within: Node, offset: number): Place | undefined => {
  let seen = 0;
  let last: Place | undefined;
  for (const node of textsIn(within)) {
    if (offset <= seen + node.length) return { node, at: offset - seen };
    seen += node.length;
    last = { node, at: node.length };
  }
  return last;
};

/** How much of what `within` says stands before this place; none when it is not in it. */
export const offsetIn = (within: Node, node: Node, at: number): number | undefined => {
  if (!within.contains(node)) return undefined;
  const range = document.createRange();
  range.setStart(within, 0);
  range.setEnd(node, at);
  return range.toString().length;
};
