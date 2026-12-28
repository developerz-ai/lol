// What an element of a drawing is painted with by name, wherever that is said: in the element, in a
// style sheet of the drawing, or in what changes the element while somebody looks at it.
import { countOf } from '../scan';
import { isHidden } from './hidden';

/** `['fill', 'url("#hills")']` */
export type Paint = readonly [property: string, value: string];

/** One that leads somewhere, and nobody can tell where. */
export const HIDDEN: Paint = ['hidden', ''];

const PAINTS: ReadonlySet<string> = new Set([
  'fill',
  'stroke',
  'marker',
  'marker-start',
  'marker-mid',
  'marker-end',
  'clip-path',
  'filter',
  'mask',
  'mask-image',
  '-webkit-mask-image',
]);
/** Elements times rules that name others: each is held against each. */
const MOST_PAIRS = 2e7;
const MOST_FOUND = 200_000;
/** Of one movement. */
const MOST_STEPS = 10_000;
/** In one sheet: a browser needs seconds to read a million of them. */
const MOST_RULES = 50_000;
/** Of all rules, those too that look along what stands beside an element. */
const MOST_HELD = 2e8;
/** Such a one is held against each of the others for each. */
const BESIDE = /~(?!=)|:has\(/i;
/** `url("#hills")` is all there is to say: a longer one would be read again for each it is for. */
const MOST_VALUE = 500;

const paintsIn = (style: CSSStyleDeclaration | undefined): readonly Paint[] =>
  [...(style ?? [])]
    .filter((name) => PAINTS.has(name))
    .map((name): Paint => [name, style?.getPropertyValue(name) ?? ''])
    .filter(([, value]) => value.includes('('))
    .map((paint) => (paint[1].length > MOST_VALUE ? HIDDEN : paint));

const plain = (text: string): string => {
  try {
    return decodeURIComponent(text);
  } catch {
    return text;
  }
};
/** What `#hills` is the name of. */
export const named = (page: Document, address: string | null | undefined): Element | null => {
  const name = address?.trim() ?? '';
  return name.startsWith('#') ? page.getElementById(plain(name.slice(1))) : null;
};
export const namesIn = (value: string): readonly string[] =>
  [...value.matchAll(/url\(["']?(#[^"')]+)/g)].map(([, name = '']) => name);

export interface Said {
  /** Of an element, in other places than the element. `href` stands for what it is a copy of. */
  readonly of: (el: Element) => readonly Paint[];
  /** In an attribute, as a style sheet would have it, whichever way it is spelled. */
  readonly here: (el: Element, name: string, value: string) => readonly Paint[];
  /** Elements that were held against a rule, for all rules. */
  readonly held: number;
}

/** `undefined`: somewhere it is said in a way that nobody can follow here. */
export const saidIn = (page: Document, all: readonly Element[]): Said | undefined => {
  const said = new Map<Element, Paint[]>();
  let found = 0;
  const say = (el: Element | null, paints: readonly Paint[]): void => {
    if (el === null) return;
    found += paints.length;
    const before = said.get(el);
    if (before === undefined) said.set(el, [...paints]);
    else for (const paint of paints) before.push(paint);
  };

  let held = 0;
  const naming: (readonly [selector: string, paints: readonly Paint[]])[] = [];
  /** Answers whether it is clear whom each is for: a step of a movement does not say it. */
  const read = (list: CSSRuleList | undefined, isIn: boolean): boolean =>
    [...(list ?? [])].every((rule) => {
      const { selectorText, style, cssRules } = rule as Partial<CSSStyleRule>;
      if (selectorText !== undefined) {
        const rules = 1 + countOf(selectorText, ',');
        held += rules * all.length * (BESIDE.test(selectorText) ? all.length : 1);
      }
      const paints = paintsIn(style);
      if (paints.length > 0) {
        if (isIn || selectorText === undefined) return false;
        naming.push([selectorText, paints]);
      }
      return read(cssRules, isIn || selectorText !== undefined);
    });
  for (const el of all) {
    if (el.localName !== 'style') continue;
    // One in another is read once more for each around it, and means nothing.
    if (el.childElementCount > 0) return undefined;
    const css = el.textContent ?? '';
    if (countOf(css, '{', MOST_RULES) === MOST_RULES || isHidden(css)) return undefined;
    const sheet = new CSSStyleSheet();
    sheet.replaceSync(css);
    if (!read(sheet.cssRules, false)) return undefined;
  }
  if (held > MOST_HELD || naming.length * all.length > MOST_PAIRS) return undefined;
  for (const [selector, paints] of naming) {
    try {
      for (const el of page.querySelectorAll(selector)) {
        say(el, paints);
        if (found > MOST_FOUND) return undefined;
      }
    } catch {
      return undefined;
    }
  }

  const scratch = document.createElement('i').style;
  const spelled = (name: string, value: string): readonly Paint[] => {
    if (!PAINTS.has(name) || !value.includes('(')) return [];
    if (value.length > MOST_VALUE || isHidden(`${name}:${value}`)) return [HIDDEN];
    scratch.cssText = '';
    scratch.setProperty(name, value);
    return paintsIn(scratch);
  };
  for (const el of all) {
    if (el.localName !== 'animate' && el.localName !== 'set') continue;
    const what = (el.getAttribute('attributeName') ?? '').trim().replace(/^xlink:/, '');
    if (/^(?:class|style|id)$/.test(what)) return undefined;
    const address = el.getAttribute('href') ?? el.getAttribute('xlink:href');
    const values = ['from', 'to', 'by'].flatMap((name) => el.getAttribute(name) ?? []);
    // Only here a `;` stands between two.
    values.push(...(el.getAttribute('values')?.split(';', MOST_STEPS + 1) ?? []));
    if (values.length > MOST_STEPS) return undefined;
    say(
      address === null ? el.parentElement : named(page, address),
      values.flatMap((value) =>
        what === 'href' ? [[what, value] as const] : spelled(what, value),
      ),
    );
  }

  return {
    of: (el) => said.get(el) ?? [],
    here: (el, name, value) => {
      if (name !== 'style') return spelled(name, value);
      return isHidden(value) ? [HIDDEN] : paintsIn((el as SVGElement).style);
    },
    held,
  };
};
