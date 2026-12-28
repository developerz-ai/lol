// As much of a browser's XML as the count of a drawing and the bounds of a Word file ask for. One that
// is no XML is refused, a bare `&` too: a test with it would prove nothing.
import { because } from '../errors';
import { styleOf } from './css';

class Node {
  readonly childNodes: Node[] = [];
  readonly attributes: {
    readonly name: string;
    readonly localName: string;
    readonly value: string;
  }[] = [];
  parentElement: Node | null = null;
  constructor(
    readonly nodeType: number,
    readonly localName: string,
    readonly nodeValue: string | null = null,
  ) {}
  getAttribute(name: string): string | null {
    return this.attributes.find((one) => one.name === name)?.value ?? null;
  }
  get style() {
    return styleOf(this.getAttribute('style') ?? '');
  }
  get textContent(): string {
    return this.nodeValue ?? this.childNodes.map((child) => child.textContent).join('');
  }
  get children(): readonly Node[] {
    return this.childNodes.filter(({ nodeType }) => nodeType === 1);
  }
  get childElementCount(): number {
    return this.children.length;
  }
  #all: readonly Node[] | undefined;
  /** Every element in it, once it is read to its end. */
  all(): readonly Node[] {
    const found: Node[] = [];
    const take = (node: Node): void => {
      for (const one of node.childNodes) {
        if (one.nodeType !== 1) continue;
        found.push(one);
        take(one);
      }
    };
    if (this.#all === undefined) take(this);
    this.#all ??= found;
    return this.#all;
  }
  /** `*`, `rect`, `.a` and lists of them; it throws at whatever else, as at one that is wrong. */
  querySelectorAll(selector: string): readonly Node[] {
    const names = selector.split(',').map((name) => name.trim());
    if (!names.every((name) => /^(?:\*|\.?[\w-]+)$/.test(name))) throw because('broken');
    return this.all().filter((one) =>
      names.some((name) =>
        name.startsWith('.')
          ? one.getAttribute('class')?.split(' ').includes(name.slice(1))
          : name === '*' || name === one.localName,
      ),
    );
  }
  #ids: ReadonlyMap<string | null, Node> | undefined;
  getElementById(id: string): Node | null {
    this.#ids ??= new Map(this.all().map((one) => [one.getAttribute('id'), one]));
    return this.#ids.get(id) ?? null;
  }
  get documentElement(): Node | undefined {
    return this.childNodes.find(({ nodeType }) => nodeType === 1);
  }
}

const TOKEN = /<\?([^?]*)\?>|<\/[^>]*>|<([\w:-]+)((?:\s+[\w:-]+="[^"]*")*)\s*(\/?)>|([^<]+)/g;

const SIGNS: Readonly<Record<string, string>> = {
  amp: '&',
  lt: '<',
  gt: '>',
  quot: '"',
  apos: "'",
};
const plain = (text: string): string => {
  if (!text.includes('&')) return text;
  if (/&(?!(?:#\d+|amp|lt|gt|quot|apos);)/.test(text)) throw because('broken');
  return text.replace(/&(#?)(\w+);/g, (_, isCode: string, name: string) =>
    isCode === '' ? (SIGNS[name] ?? '') : String.fromCharCode(Number(name)),
  );
};
/** A blank as it is written is a space there, whichever it was; one by its number stays. */
const attributeOf = (text: string): string => plain(text.replace(/[\t\n\r]/g, ' '));

export class Parser {
  parseFromString(text: string): Node {
    const page = new Node(9, '#document');
    let into = page;
    const put = (node: Node): Node => {
      node.parentElement = into;
      into.childNodes.push(node);
      return node;
    };
    for (const [whole, order, tag, attributes = '', end, words] of text.matchAll(TOKEN)) {
      if (order !== undefined) put(new Node(7, '', order));
      else if (words !== undefined) put(new Node(3, '', plain(words)));
      else if (tag === undefined) into = into.parentElement ?? page;
      else {
        const node = put(new Node(1, tag.replace(/^.*:/, '')));
        for (const [, name = '', value = ''] of attributes.matchAll(/([\w:-]+)="([^"]*)"/g)) {
          node.attributes.push({
            name,
            localName: name.replace(/^.*:/, ''),
            value: attributeOf(value),
          });
        }
        if (end === '') into = node;
      }
      if (whole === '') break;
    }
    if (into !== page) throw because('broken');
    return page;
  }
}
