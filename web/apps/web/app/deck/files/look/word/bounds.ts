// What the library must not get: it holds some attributes against patterns that take the square of
// their length, and looks through some lists once for each that names something in them, so that a few
// kilobytes in a zip stop the page for an hour. No file of a person has these at such a length: they are
// widths, sizes, names of fonts, and the lists and links of some 500 pages.
import { countOf, isDeeper } from '../scan';

const LONG = 200;
/** By their names in all of the library, whatever element they stand in. */
const MEASURED: ReadonlySet<string> = new Set(
  `ascii asciiTheme eastAsia font sz space w h x y cx cy weight pos left right top bottom start end
  header footer gutter before after firstLine hanging topFromText bottomFromText leftFromText
  rightFromText`.split(/\s+/),
);
/** `val` is a measure on these alone: on others a program keeps what it likes, as long as it likes. */
const MEASURED_BY_VALUE: ReadonlySet<string> = new Set([
  'sz',
  'position',
  'trHeight',
  'defaultTabStop',
]);
/** The library measures nothing of them, and a drawing says for each letter where it stands. */
const WORDS: ReadonlySet<string> = new Set(['text', 'tspan']);
/** An element and its end; 500 pages have half as many. */
const MOST_TAGS = 1_000_000;
/** In each other: as deep as other readers of XML go. */
const DEEPEST = 256;
/** Of one element each with each: a browser looks through those before it to hand one out. */
const MOST_NAMES = 5e7;
/**
 * What holds the links and pictures of a part, and the kinds of all files, by its name wherever it says
 * it: the unzipper of the library takes `a.rels/.` for `a.rels`. It looks for each from the first one on.
 */
const LISTS = /\.rels|\[Content_Types\]/;
/** Ten on each of 500 pages. */
const MOST_LISTED = 5000;
/** Levels of lists times what names one of them, and levels that are written down. */
const [MOST_SOUGHT, MOST_LEVELS] = [2e8, 100_000];

const said = (el: Element, name: string): string | undefined =>
  [...el.attributes].find(({ localName }) => localName === name)?.value;

/** The library writes down each level of a list once more for each that uses it. */
const areListsBounded = (page: Document): boolean => {
  const levels = new Map<string | undefined, number>();
  let all = 0;
  for (const list of page.querySelectorAll('abstractNum')) {
    const id = said(list, 'abstractNumId');
    levels.set(id, (levels.get(id) ?? 0) + list.childElementCount);
    all += list.childElementCount;
  }
  const uses = page.querySelectorAll('num');
  if (all * (uses.length + page.querySelectorAll('numPicBullet').length) > MOST_SOUGHT)
    return false;
  let written = 0;
  for (const { children } of uses) {
    const list = [...children].find(({ localName }) => localName === 'abstractNumId');
    written += levels.get(list && said(list, 'val')) ?? 0;
  }
  return written <= MOST_LEVELS;
};

const isMeasured = (tag: string, name: string): boolean =>
  name === 'val' ? MEASURED_BY_VALUE.has(tag) : MEASURED.has(name) && !WORDS.has(tag);

export const isBounded = (xml: string, name: string): boolean => {
  if (countOf(xml, '<', MOST_TAGS) === MOST_TAGS || isDeeper(xml, DEEPEST)) return false;
  const page = new DOMParser().parseFromString(xml, 'application/xml');
  if (LISTS.test(name) && page.documentElement.childElementCount > MOST_LISTED) return false;
  let names = 0;
  for (const el of page.querySelectorAll('*')) {
    const { attributes, localName: tag } = el;
    // The one measure that is no attribute. One in another would be read once more for each around it.
    if (tag === 'posOffset') {
      if (el.childElementCount > 0 || (el.textContent?.length ?? 0) > LONG) return false;
    }
    names += attributes.length ** 2;
    if (names > MOST_NAMES) return false;
    for (const { localName, value } of attributes) {
      if (value.length > LONG && isMeasured(tag, localName)) return false;
    }
  }
  return areListsBounded(page);
};
