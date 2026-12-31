// Words marked in the text without an element around them: the painted lines stay as they are.
import { rangesIn, type Span } from './where';

/** Also the names in `code.module.scss`. */
export type Highlighted = 'lol-find' | 'lol-front' | 'lol-same';

/** A few browsers of before 2025 do not have it. */
export const canHighlight = (): boolean =>
  typeof Highlight === 'function' && typeof CSS === 'object' && 'highlights' in CSS;

/** Some lines on the page, and what of the text is in them. */
export interface Box extends Span {
  readonly element: Node;
}

/** The last one takes the place of the one before; without any the name is free again. */
export const highlight = (
  name: Highlighted,
  boxes: readonly Box[],
  spans: readonly Span[],
): void => {
  if (!canHighlight()) return;
  const all = new Highlight();
  let next = 0;
  for (const { element, from, to } of boxes) {
    while ((spans[next]?.from ?? to) < from) next += 1;
    const own: Span[] = [];
    for (let span = spans[next]; span !== undefined && span.from < to; span = spans[next]) {
      own.push({ from: span.from - from, to: span.to - from });
      next += 1;
    }
    if (own.length > 0) for (const range of rangesIn(element, own)) all.add(range);
  }
  if (all.size === 0) CSS.highlights.delete(name);
  else CSS.highlights.set(name, all);
};
