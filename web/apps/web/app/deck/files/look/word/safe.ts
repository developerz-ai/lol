// The elements of a Word file as docx-preview asks for them, made one by one: only tags that show
// something, and no property but those a table or a link needs. So nothing in a file can become a
// script, a frame or a form, whatever is in it and whatever the library makes of it.
import { isPicture } from '../data';
import { because } from '../errors';
import { measure } from '../image/address';
import { plain, plainRules } from './sheet';

interface Asked {
  readonly ns?: string;
  readonly tagName: string;
  readonly className?: string;
  readonly style?: Readonly<Record<string, string>> | string;
  readonly children?: readonly (Asked | Node | string | null)[];
  readonly [property: string]: unknown;
}

const HTML = new Set(
  'a article br col colgroup div em img ins del li ol p section span strong sub sup table tbody td th thead tr ul header footer'.split(
    ' ',
  ),
);
const OTHER = /^http:\/\/www\.w3\.org\/(?:2000\/svg|1998\/Math\/MathML)$/;
/** Of drawings and formulas: shapes and signs, nothing that loads or runs. */
const SIGNS = /^(?:svg|g|rect|line|ellipse|circle|path|polyline|polygon|text|tspan|m[a-z]+|math)$/;
const NUMBERS: ReadonlySet<string> = new Set(['colSpan', 'rowSpan', 'start']);

/**
 * So many come of some 500 pages. A header of a thousand lines and a thousand pages are a few
 * kilobytes in the file, and a million of them here.
 */
const MOST = 100_000;
/** Of one sheet: a style can take over all of another one, and thousands can take that. */
const MOST_CSS = 4 * 1024 * 1024;

export interface Maker {
  readonly h: (asked: Asked | Node | string) => Node;
  /** What its stylesheets say of its own pages. */
  readonly css: string[];
}

/** `picture`: what one is called for who cannot see it; the library does not hand on more. */
export const makerFor = (picture: string, link: (address: string) => void): Maker => {
  const css: string[] = [];
  let made = 0;
  const fill = (node: Node, children: Asked['children'] = []): Node => {
    for (const child of children) if (child !== null) node.appendChild(h(child));
    return node;
  };
  const h = (asked: Asked | Node | string): Node => {
    if (typeof asked !== 'string' && asked instanceof Node) return asked;
    made += 1;
    if (made > MOST) throw because('tooLong');
    if (typeof asked === 'string') return document.createTextNode(asked);
    const { ns, tagName, className, style, children } = asked;
    if (tagName === 'style') {
      for (const text of children ?? []) {
        if (typeof text !== 'string') continue;
        if (text.length > MOST_CSS) throw because('tooLong');
        css.push(plainRules(text));
      }
      return document.createDocumentFragment();
    }
    if (tagName === '#comment') return document.createComment('');
    if (tagName === '#fragment') return fill(document.createDocumentFragment(), children);
    const isOther = ns !== undefined && OTHER.test(ns);
    if (isOther ? !SIGNS.test(tagName) : !HTML.has(tagName)) {
      return fill(document.createElement('span'), children);
    }
    const element = (
      isOther ? document.createElementNS(ns, tagName) : document.createElement(tagName)
    ) as HTMLElement;
    if (className !== undefined) element.setAttribute('class', className);
    if (typeof style === 'string') element.style.cssText = style;
    else if (style !== undefined) Object.assign(element.style, style);
    if (style !== undefined) element.style.cssText = plain(element.style);
    for (const [name, value] of Object.entries(asked)) {
      if (NUMBERS.has(name) && Number.isInteger(Number(value))) {
        element.setAttribute(name.toLowerCase(), String(value));
      }
    }
    if (tagName === 'img') {
      element.setAttribute('alt', picture);
      // The library sets it once it has unpacked it. From the file itself, and no drawing: a few
      // lines of one can stop the page (`image/work.ts`).
      Object.defineProperty(element, 'src', {
        set: (address: unknown) => {
          const src = String(address);
          if (!isPicture(src)) return;
          // One of too many pixels, or none at all: its word stays.
          void measure(src).then(
            () => element.setAttribute('src', src),
            () => undefined,
          );
        },
      });
    }
    if (tagName === 'a') {
      const { href } = asked;
      element.setAttribute('role', 'link');
      element.tabIndex = 0;
      element.title = typeof href === 'string' ? href : '';
      const open = (): void => link(element.title);
      element.addEventListener('click', open);
      element.addEventListener('keydown', (event) => event.key === 'Enter' && open());
    }
    return fill(element, children);
  };
  return { h, css };
};
