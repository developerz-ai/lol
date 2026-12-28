// What an element of a drawing is painted with by name, wherever that is said: in the element, in a
// style sheet of the drawing, or in what changes the element while somebody looks at it.
import { dataType, isPicture } from '../data';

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
/** A sheet on the net is not loaded for a picture; one that is written into its address is. */
const IMPORT = /@import(?!\s*(?:url\(\s*)?["']?https?:)/i;
/** Signs that no key has, in what is only words. */
const WORDS = /^\s*(?:content|font-family)\s*:[^(]*$/i;
const FONT = /^(?:font\/|application\/(?:x-)?font|application\/octet-stream$)/;

/**
 * Whether some CSS leads to something that cannot be seen in it: to a name that is handed on or
 * spelled by numbers, or to a file in an address that is neither a picture nor a font.
 */
export const isHidden = (css: string): boolean =>
  IMPORT.test(css) ||
  [...css.replace(/\s+/g, '').matchAll(/data:[^,;]*/gi)].some(
    ([head]) => !isPicture(`${head},`) && !FONT.test(dataType(`${head},`) ?? ''),
  ) ||
  css.split(/[;{}]/).some((part) => {
    if (part.includes('\\')) return !WORDS.test(part);
    return /url\(/i.test(part) && /(?:^|[\s/])--|var\(/i.test(part);
  });

const paintsIn = (style: CSSStyleDeclaration | undefined): readonly Paint[] =>
  [...(style ?? [])]
    .filter((name) => PAINTS.has(name))
    .map((name): Paint => [name, style?.getPropertyValue(name) ?? ''])
    .filter(([, value]) => value.includes('('));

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
  readonly rules: number;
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
    else before.push(...paints);
  };

  let rules = 0;
  const naming: (readonly [selector: string, paints: readonly Paint[]])[] = [];
  /** Answers whether it is clear whom each is for: a step of a movement does not say it. */
  const read = (list: CSSRuleList | undefined, isIn: boolean): boolean =>
    [...(list ?? [])].every((rule) => {
      const { selectorText, style, cssRules } = rule as Partial<CSSStyleRule>;
      rules += 1;
      const paints = paintsIn(style);
      if (paints.length > 0) {
        if (isIn || selectorText === undefined) return false;
        naming.push([selectorText, paints]);
      }
      return read(cssRules, isIn || selectorText !== undefined);
    });
  for (const el of all) {
    if (el.localName !== 'style') continue;
    const css = el.textContent ?? '';
    if (isHidden(css)) return undefined;
    const sheet = new CSSStyleSheet();
    sheet.replaceSync(css);
    if (!read(sheet.cssRules, false)) return undefined;
  }
  if (naming.length * all.length > MOST_PAIRS) return undefined;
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

  for (const el of all) {
    if (el.localName !== 'animate' && el.localName !== 'set') continue;
    const what = (el.getAttribute('attributeName') ?? '').trim().replace(/^xlink:/, '');
    if (/^(?:class|style|id)$/.test(what)) return undefined;
    const address = el.getAttribute('href') ?? el.getAttribute('xlink:href');
    const values = ['from', 'to', 'by', 'values'].flatMap(
      (name) => el.getAttribute(name)?.split(';') ?? [],
    );
    say(
      address === null ? el.parentElement : named(page, address),
      values.map((value): Paint => [what, value]),
    );
  }

  const scratch = document.createElement('i').style;
  const spelled = (name: string, value: string): readonly Paint[] => {
    if (!PAINTS.has(name) || !value.includes('(')) return [];
    if (isHidden(`${name}:${value}`)) return [HIDDEN];
    scratch.cssText = '';
    scratch.setProperty(name, value);
    return paintsIn(scratch);
  };
  return {
    of: (el) =>
      (said.get(el) ?? []).flatMap(([name, value]) =>
        name === 'href' ? [[name, value] as const] : spelled(name, value),
      ),
    here: (el, name, value) => {
      if (name !== 'style') return spelled(name, value);
      return isHidden(value) ? [HIDDEN] : paintsIn((el as SVGElement).style);
    },
    rules,
  };
};
