// Markdown as elements: every string a text node, so nothing in it can become markup, and what is HTML
// in it is read as it is written. A picture on the net would tell its host who reads this, so it is a link.
import type { parseMarkdown } from '@ultimat3/ui';
import { webPage } from '../../../parts/web-page';
import colours from '../../code.module.scss';
import { languageIn } from '../../kinds';
import { paint } from '../../paint';
import { make } from '../dom';
import type { Stage } from '../viewer';
import { leads, slugs } from './leads';
import type { Wanted } from './pictures';

export type Block = ReturnType<typeof parseMarkdown>[number];
type Inline = Extract<Block, { kind: 'paragraph' }>['children'][number];
type Child = Node | string;

const COPIED_MS = 2000;

/** The words of it, without what they look like. */
const plain = (nodes: readonly Inline[]): string =>
  nodes
    .map((node) => {
      if (node.kind === 'image') return node.alt;
      if ('text' in node) return node.text;
      return 'children' in node ? plain(node.children) : ' ';
    })
    .join('');

/** The elements of one file. */
export class Paper {
  readonly #headings = new Map<string, HTMLElement>();
  readonly #slugs = slugs();
  readonly pictures = new Map<Element, Wanted>();

  constructor(
    private readonly stage: Stage,
    /** Pictures that the file holds itself, by the address they have in it. */
    private readonly held: (address: string) => Wanted | undefined = () => undefined,
  ) {}

  #link(href: string, nodes: readonly Inline[]): readonly Child[] {
    const children = nodes.flatMap((node) => this.inline(node, true));
    const { stage } = this;
    const to = leads(stage.source.path, href);
    const page = webPage(href);
    if (to === undefined && page === undefined) return children;
    const link = make('a', undefined, children);
    link.href = page ?? '#';
    if (page !== undefined) {
      link.target = '_blank';
      link.rel = 'noreferrer';
    }
    link.addEventListener('click', (event) => {
      // Held with a key it is the browser's, as any link; one into the server has no address there.
      if (page !== undefined && (event.ctrlKey || event.metaKey || event.shiftKey)) return;
      event.preventDefault();
      if (page !== undefined) stage.link(page);
      else if (to?.path !== undefined) stage.go(to.path, to.line);
      else this.#headings.get(to?.heading ?? '')?.scrollIntoView();
    });
    return [link];
  }

  #beside(src: string): Wanted | undefined {
    const { source } = this.stage;
    const path = leads(source.path, src)?.path;
    if (path === undefined) return undefined;
    return { from: source.at(path), isDrawing: /\.svg$/i.test(path), words: path };
  }

  #picture(src: string, alt: string, isLinked: boolean): readonly Child[] {
    const page = webPage(src);
    if (page !== undefined) {
      const words: Inline = { kind: 'text', text: alt || src };
      if (isLinked) return [words.text];
      const [link] = this.#link(src, [words]);
      if (link instanceof HTMLElement)
        link.title = this.stage.t('look.remotePicture', { name: src });
      return link === undefined ? [] : [link];
    }
    const wanted = this.held(src) ?? this.#beside(src);
    if (wanted === undefined) return [alt || src];
    const image = make('img');
    image.alt = alt;
    this.pictures.set(image, alt === '' ? wanted : { ...wanted, words: alt });
    return [image];
  }

  inline(node: Inline, isLinked = false): readonly Child[] {
    const all = (nodes: readonly Inline[]): Child[] =>
      nodes.flatMap((each) => this.inline(each, isLinked));
    switch (node.kind) {
      case 'text':
        return [node.text];
      case 'code':
        return [make('code', undefined, [node.text])];
      case 'em':
      case 'strong':
      case 'del':
        return [make(node.kind, undefined, all(node.children))];
      case 'link':
        return isLinked ? all(node.children) : this.#link(node.href, node.children);
      case 'image':
        return this.#picture(node.src, node.alt, isLinked);
      case 'break':
        return [make('br')];
    }
  }

  readonly #line = (nodes: readonly Inline[]): Child[] =>
    nodes.flatMap((node) => this.inline(node));

  /** In the colours of the files; `info` is what stands after the fence: `ts`, `bash {1,3}`. */
  code(text: string, info: string): HTMLElement {
    const { t } = this.stage;
    const ending = /^[\w+#-]+/.exec(info.trim())?.[0] ?? '';
    const lines = paint(text, languageIn(`x.${ending}`, text)).flatMap((line, at) => [
      ...(at === 0 ? [] : ['\n']),
      ...line.map(([colour, words]) => {
        if (colour === undefined) return words;
        const piece = make('span', undefined, [words]);
        piece.className = colours[colour] ?? '';
        return piece;
      }),
    ]);
    const pre = make('pre', undefined, [make('code', undefined, lines)]);
    pre.tabIndex = 0;
    const copy = make('button', 'copy', [t('deck.copy')]);
    copy.type = 'button';
    copy.addEventListener('click', () => {
      navigator.clipboard.writeText(text).then(() => {
        copy.textContent = t('deck.copied');
        setTimeout(() => {
          copy.textContent = t('deck.copy');
        }, COPIED_MS);
      }, this.stage.fail);
    });
    return make('div', 'fence', [pre, copy]);
  }

  #heading(level: number, nodes: readonly Inline[]): HTMLElement {
    // Under the name of the window, and the one of the file.
    const heading = make(`h${Math.min(6, level + 2)}` as 'h3', undefined, this.#line(nodes));
    heading.dataset.level = String(level);
    this.#headings.set(this.#slugs(plain(nodes)), heading);
    return heading;
  }

  #list(block: Extract<Block, { kind: 'list' }>): HTMLElement {
    const items = block.items.map(({ checked, children }) => {
      const [first, ...rest] = children;
      // Its first words stand beside its number or its box, whatever comes under them.
      const words = first?.kind === 'paragraph' ? first.children : undefined;
      const inside =
        words === undefined ? this.blocks(children) : [...this.#line(words), ...this.blocks(rest)];
      const item = make('li', undefined, inside);
      if (checked !== null) {
        const box = make('input');
        box.type = 'checkbox';
        box.checked = checked;
        box.disabled = true;
        box.setAttribute('aria-label', plain(words ?? []));
        item.prepend(box);
        item.dataset.task = 'true';
      }
      return item;
    });
    if (!block.ordered) return make('ul', undefined, items);
    const list = make('ol', undefined, items);
    list.start = block.start;
    return list;
  }

  #table({ align, head, rows }: Extract<Block, { kind: 'table' }>): HTMLElement {
    const row = (tag: 'th' | 'td', cells: (typeof rows)[number]): HTMLElement =>
      make(
        'tr',
        undefined,
        cells.map((cell, at) => {
          const made = make(tag, undefined, this.#line(cell));
          if (tag === 'th') made.setAttribute('scope', 'col');
          made.dataset.align = align[at] ?? 'start';
          return made;
        }),
      );
    const table = make('table', undefined, [
      make('thead', undefined, [row('th', head)]),
      make(
        'tbody',
        undefined,
        rows.map((cells) => row('td', cells)),
      ),
    ]);
    const wide = make('div', 'wide', [table]);
    wide.tabIndex = 0;
    return wide;
  }

  readonly #block = (block: Block): Child => {
    switch (block.kind) {
      case 'heading':
        return this.#heading(block.level, block.children);
      case 'paragraph':
        return make('p', undefined, this.#line(block.children));
      case 'code':
        return this.code(block.text, block.info);
      case 'quote':
        return make('blockquote', undefined, this.blocks(block.children));
      case 'list':
        return this.#list(block);
      case 'table':
        return this.#table(block);
      case 'rule':
        return make('hr');
      case 'text':
        return make('p', undefined, [block.text]);
    }
  };

  blocks(blocks: readonly Block[]): readonly Child[] {
    return blocks.map(this.#block);
  }
}
