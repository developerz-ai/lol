// What the library must not get: it holds some attributes against patterns that take the square of
// their length, so that a kilobyte in a zip stops the page for an hour. No file of a person has these
// at such a length: they are widths, sizes and names of fonts.
import { countOf } from '../scan';

const LONG = 200;
/** By their names in all of the library, whatever element they stand in. */
const MEASURED: ReadonlySet<string> = new Set(
  `ascii asciiTheme eastAsia font val sz space w h x y cx cy weight pos left right top bottom start end
  header footer gutter before after firstLine hanging topFromText bottomFromText leftFromText
  rightFromText`.split(/\s+/),
);
/** An element and its end; 500 pages have half as many. */
const MOST_TAGS = 1_000_000;

export const isBounded = (xml: string): boolean => {
  if (countOf(xml, '<', MOST_TAGS) === MOST_TAGS) return false;
  const page = new DOMParser().parseFromString(xml, 'application/xml');
  for (const el of page.querySelectorAll('*')) {
    // The one measure that is no attribute.
    if (el.localName === 'posOffset' && (el.textContent?.length ?? 0) > LONG) return false;
    // What a program keeps in a file for itself, as long as it likes; the library reads none of it.
    if (el.localName === 'docVar') continue;
    for (const { localName, value } of el.attributes) {
      if (value.length > LONG && MEASURED.has(localName)) return false;
    }
  }
  return true;
};
