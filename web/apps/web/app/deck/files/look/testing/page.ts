// As much of a browser as the viewers use that draw without Solid, for their tests: elements that
// hold each other and hear events, and observers a test calls by hand.
import { Sheet, styleOf } from './css';
import { Parser } from './xml';

type Child = El | string;

export class El extends EventTarget {
  static readonly DOCUMENT_POSITION_PRECEDING = 2;
  readonly attributes: Record<string, string> = {};
  readonly dataset: Record<string, string> = {};
  readonly style = styleOf();
  readonly captured: number[] = [];
  children: Child[] = [];
  parent: El | undefined;
  shadowRoot: El | undefined;
  adoptedStyleSheets: unknown[] = [];
  className = '';
  tabIndex = -1;
  title = '';
  [more: string]: unknown;
  // A window of 400 × 300, and what is in it as large as a test says.
  clientWidth = 400;
  clientHeight = 300;
  offsetTop = 0;
  offsetHeight = 0;
  offsetWidth = 0;
  scrollTop = 0;
  scrollLeft = 0;

  constructor(readonly tagName: string) {
    super();
  }
  append(...children: Child[]): void {
    for (const child of children) this.appendChild(child);
  }
  appendChild(child: Child): Child {
    if (child instanceof El) {
      if (child.tagName === '#fragment') {
        this.append(...child.children);
        return child;
      }
      child.remove();
      child.parent = this;
    }
    this.children.push(child);
    return child;
  }
  prepend(child: El): void {
    this.appendChild(child);
    this.children = [child, ...this.children.filter((each) => each !== child)];
  }
  replaceChildren(...children: Child[]): void {
    for (const child of this.children) if (child instanceof El) child.parent = undefined;
    this.children = [];
    this.append(...children);
  }
  remove(): void {
    const { parent } = this;
    if (parent !== undefined) parent.children = parent.children.filter((each) => each !== this);
    this.parent = undefined;
  }
  /** Beside this one, in the same parent. */
  #beside(child: El, step: 0 | 1): void {
    const { parent } = this;
    if (parent === undefined) return;
    child.remove();
    child.parent = parent;
    parent.children.splice(parent.children.indexOf(this) + step, 0, child);
  }
  before(child: El): void {
    this.#beside(child, 0);
  }
  after(child: El): void {
    this.#beside(child, 1);
  }
  replaceWith(words: string): void {
    const { parent } = this;
    if (parent !== undefined) {
      parent.children = parent.children.map((each) => (each === this ? words : each));
    }
    this.parent = undefined;
  }
  contains(other: El): boolean {
    return other === this || (other.parent !== undefined && this.contains(other.parent));
  }
  /** Of two in the same parent. */
  compareDocumentPosition(other: El): number {
    const all = this.parent?.children ?? [];
    return all.indexOf(other) < all.indexOf(this) ? 2 : 4;
  }
  attachShadow(): El {
    this.shadowRoot = new El('#shadow');
    return this.shadowRoot;
  }
  setAttribute(name: string, value: string): void {
    this.attributes[name] = value;
  }
  removeAttribute(name: string): void {
    delete this.attributes[name];
    if (name === 'src') this.src = '';
  }
  getAttribute(name: string): string | null {
    return this.attributes[name] ?? null;
  }
  getBoundingClientRect() {
    return { left: 0, top: 0, width: this.clientWidth, height: this.clientHeight };
  }
  get ownerDocument(): Document {
    return document;
  }
  getRootNode(): El {
    return this.parent?.getRootNode() ?? this;
  }
  setPointerCapture(id: number): void {
    this.captured.push(id);
  }
  releasePointerCapture(): void {}
  focus(): void {
    Object.assign(document, { activeElement: this });
  }
  scrollIntoView(): void {
    this.scrolledTo = true;
  }
  get textContent(): string {
    return this.children
      .map((child) => (typeof child === 'string' ? child : child.textContent))
      .join('');
  }
  set textContent(text: string) {
    this.replaceChildren(text);
  }
  /** All of this tag in it, however deep. */
  all(tag: string): readonly El[] {
    return this.children.flatMap((child) =>
      child instanceof El ? [...(child.tagName === tag ? [child] : []), ...child.all(tag)] : [],
    );
  }
  querySelectorAll(tag: string): readonly El[] {
    return this.all(tag);
  }
  /** An event with these fields; answers whether somebody took it for himself. */
  fire(type: string, fields: Readonly<Record<string, unknown>> = {}): boolean {
    const event = new Event(type, { cancelable: true });
    for (const [name, value] of Object.entries(fields)) {
      Object.defineProperty(event, name, { value });
    }
    return !this.dispatchEvent(event);
  }
}

/** A picture has loaded a moment after it has an address. How large it is a test says in `onMade`. */
const loading = (image: El): El => {
  let src: unknown;
  return Object.defineProperty(image, 'src', {
    configurable: true,
    get: () => src,
    set: (address: unknown) => {
      src = address;
      if (address !== '') queueMicrotask(() => image.fire('load'));
    },
  });
};

class Observer {
  static readonly all = new Set<Observer>();
  readonly seen: El[] = [];
  constructor(readonly told: (entries: readonly unknown[]) => void) {
    Observer.all.add(this);
  }
  observe(el: El): void {
    this.seen.push(el);
  }
  unobserve(el: El): void {
    this.seen.splice(this.seen.indexOf(el), 1);
  }
  disconnect(): void {
    Observer.all.delete(this);
  }
}

export interface FakePage extends Disposable {
  readonly body: El;
  /** Elements as they are made: a test gives them what a browser would. */
  onMade: (el: El) => void;
  /** Addresses of blobs that nobody has let go of. */
  readonly urls: Map<string, Blob>;
  /** Every window that is watched has another size. */
  resized(): void;
  /** These came into sight, or left it. */
  sight(els: readonly El[], isIntersecting: boolean): void;
  readonly watching: () => number;
}

/** Puts it in place of what Bun has not, until it is disposed. */
export const aPage = (more: Readonly<Record<string, unknown>> = {}): FakePage => {
  class Sizes extends Observer {}
  class Sights extends Observer {}
  const urls = new Map<string, Blob>();
  const page: FakePage = {
    body: new El('body'),
    onMade: () => undefined,
    urls,
    resized: () => {
      for (const one of Observer.all) if (one instanceof Sizes) one.told([]);
    },
    sight: (els, isIntersecting) => {
      for (const one of Observer.all) {
        if (one instanceof Sights) one.told(els.map((target) => ({ target, isIntersecting })));
      }
    },
    watching: () => Observer.all.size,
    [Symbol.dispose]: () => {
      for (const [name, was] of before) {
        if (was === undefined) Reflect.deleteProperty(globalThis, name);
        else Object.defineProperty(globalThis, name, was);
      }
      Object.assign(URL, address);
      Observer.all.clear();
    },
  };
  const make = (tag: string): El => {
    const el = tag === 'img' ? loading(new El(tag)) : new El(tag);
    page.onMade(el);
    return el;
  };
  const globals: Record<string, unknown> = {
    document: Object.assign(new EventTarget(), {
      createElement: make,
      createElementNS: (_: string, tag: string) => make(tag),
      createDocumentFragment: () => new El('#fragment'),
      createTextNode: (text: string) => text,
      createComment: () => '',
      body: page.body,
      activeElement: page.body,
      getSelection: () => null,
      adoptedStyleSheets: [],
    }),
    Node: El,
    ResizeObserver: Sizes,
    IntersectionObserver: Sights,
    CSSStyleSheet: Sheet,
    DOMParser: Parser,
    devicePixelRatio: 1,
    ...more,
  };
  const before = Object.keys(globals).map(
    (name) => [name, Object.getOwnPropertyDescriptor(globalThis, name)] as const,
  );
  for (const [name, value] of Object.entries(globals)) {
    Object.defineProperty(globalThis, name, { value, configurable: true, writable: true });
  }
  const { createObjectURL, revokeObjectURL } = URL;
  const address = { createObjectURL, revokeObjectURL };
  URL.createObjectURL = (blob) => {
    const url = createObjectURL.call(URL, blob);
    urls.set(url, blob as Blob);
    return url;
  };
  URL.revokeObjectURL = (url) => {
    revokeObjectURL.call(URL, url);
    urls.delete(url);
  };
  return page;
};
