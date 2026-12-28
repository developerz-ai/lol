// What a Word file says of how it looks, as plain rules for its own pages. The library writes names of
// fonts and styles into its CSS as the file has them, and a name can close the rule it stands in and
// go on with others: for the place the pages stand in, or for an address that hears who reads.
import { isPicture } from '../data';

/** Elements and classes by their names, each in another one, and the sign before an item. */
const OWN = /^[\w\s.>\u0080-\uffff-]+(?:::?before)?$/;
/** One after the other: words between quotes, a whole address, and what else loads something. */
const PIECE =
  /"[^"\\]*(?:\\[\s\S][^"\\]*)*"|'[^'\\]*(?:\\[\s\S][^'\\]*)*'|url\(\s*(?:"([^"\\]*)"|'([^'\\]*)')\s*\)|url\(([^)"'\\]*)\)|(?:url|src|image|image-set)\(/gi;
const STAYS: ReadonlySet<string> = new Set(['static', 'relative', 'absolute']);

const isPlain = (name: string, value: string): boolean => {
  if (value === '') return false;
  if (name === 'position') return STAYS.has(value);
  // Where a browser keeps a value as it was written, a letter can be written as its number.
  const isRaw = name.startsWith('--') || value.includes('var(');
  if (value.includes('\\') && (isRaw || name !== 'content')) return false;
  // Between its signs a remark can hide what is a quote and what is none.
  if (isRaw && value.includes('/*')) return false;
  for (const [piece, twice, once, bare] of value.matchAll(PIECE)) {
    // A picture of the file itself is the sign of a list; a drawing could stop the page.
    if (!/^["']/.test(piece) && !isPicture(twice ?? once ?? bare ?? '')) return false;
  }
  return true;
};

/** For a font that is not here: of its kind, and not whatever the browser has first. */
const kindOf = (font: string): string => {
  if (/courier|consol|mono|code/i.test(font)) return 'monospace';
  return /times|georgia|garamond|cambria|roman|book|palatino|minion/i.test(font)
    ? 'serif'
    : 'sans-serif';
};

/** The declarations of it that only say how something looks. */
export const plain = (style: CSSStyleDeclaration): string =>
  [...style]
    .map((name) => [name, style.getPropertyValue(name)] as const)
    .filter(([name, value]) => isPlain(name, value))
    .map(([name, value]) =>
      name === 'font-family' ? `${name}: ${value}, ${kindOf(value)};` : `${name}: ${value};`,
    )
    .join(' ');

export const plainRules = (css: string): string => {
  const sheet = new CSSStyleSheet();
  sheet.replaceSync(css);
  return [...sheet.cssRules]
    .filter((rule): rule is CSSStyleRule => 'selectorText' in rule)
    .filter(({ selectorText }) => selectorText.split(',').every((one) => OWN.test(one)))
    .map(({ selectorText, style }) => `${selectorText} { ${plain(style)} }`)
    .join('\n');
};
