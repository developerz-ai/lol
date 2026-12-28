// A Markdown file as a document: every string a text node, so nothing in it can become markup, and
// what is HTML in it is read as it is written. Its pictures come from beside it on the server; one on
// the net would tell its host who reads this, so that is a link.
import { parseMarkdown } from '@ultimat3/ui';
import { MAX_FILE_BYTES } from '@web/protocol';
import { asSeen } from '../../../parts/from-relay';
import { webPage } from '../../../parts/web-page';
import files from '../../files.module.scss';
import { languageIn } from '../../kinds';
import { paint } from '../../paint';
import { make } from '../dom';
import { because } from '../errors';
import { type Address, drawingAt, pictureAt } from '../image/address';
import { MOST_WORK } from '../image/work';
import { Lane } from '../lane';
import type { Source } from '../source';
import type { Stage, Viewer } from '../viewer';
import { leads, slugs } from './leads';

type Block = ReturnType<typeof parseMarkdown>[number];
type Inline = Extract<Block, { kind: 'paragraph' }>['children'][number];
type Child = Node | string;

const MOST_PICTURE = 16 * 1024 * 1024;
/** Of all that were near: each is kept until the window is closed. */
const MOST_PICTURES = 128 * 1024 * 1024;
/** So many may be too large for what is left of that; after them no other is asked for. */
const MOST_MISSES = 10;
/** Asked for before it is seen. */
const NEAR = '600px 0px';
const COPIED_MS = 2000;
/** What some tools keep on top of a file: its title and its settings. */
const FRONT = /^---\n([\s\S]*?)\n---(?:\n|$)/;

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
class Paper {
  readonly #headings = new Map<string, HTMLElement>();
  readonly #slugs = slugs();
  /** Pictures that are asked for when they come near. */
  readonly pictures = new Map<Element, string>();

  constructor(private readonly stage: Stage) {}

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
    const to = leads(this.stage.source.path, src);
    if (to?.path === undefined) return [alt || src];
    const image = make('img');
    image.alt = alt;
    this.pictures.set(image, to.path);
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
        piece.className = files[colour] ?? '';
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

export const markdown: Viewer = async (stage) => {
  const { source, signal } = stage;
  const text = asSeen(new TextDecoder().decode(await source.whole(MAX_FILE_BYTES, stage.progress)));
  const [front = '', settings] = FRONT.exec(text) ?? [];
  const made = new Paper(stage);
  const page = make('div', 'document', [
    ...(settings === undefined ? [] : [made.code(settings, 'yaml')]),
    ...made.blocks(parseMarkdown(text.slice(front.length))),
  ]);
  const scroller = make('div', 'reader', [page]);
  stage.el.append(scroller);

  const letGo: (() => void)[] = [];
  /** For all the drawings in it: a page of heavy ones stands still as long as one that is too heavy. */
  let work = MOST_WORK;
  /** The same for the bytes of all of its pictures. */
  let room = MOST_PICTURES;
  let misses = MOST_MISSES;
  /** Two at a time, so that the others are not asked for after so many misses. */
  const turns = new Lane();
  const drawn = async (from: Source): Promise<Address> => {
    if (work < 0) throw because('tooMuch');
    const address = await drawingAt(from);
    work -= address.work;
    if (work < 0) throw because('tooMuch');
    return address;
  };
  const show = async (image: HTMLImageElement, path: string): Promise<void> => {
    const from = source.at(path);
    try {
      if (misses === 0) throw because('tooMuch');
      const size = await from.size();
      if (size > Math.min(MOST_PICTURE, room)) {
        misses = Math.max(0, misses - 1);
        throw because('tooMuch');
      }
      room -= size;
      const { src, letGo: end } = await (/\.svg$/i.test(path)
        ? drawn(from)
        : pictureAt(from, MOST_PICTURE));
      if (signal.aborted) return end();
      letGo.push(end);
      image.src = src;
    } catch {
      // Not there, no picture, or too much of one: what it is of is in the text beside it.
      if (!signal.aborted) image.replaceWith(image.alt || path);
    }
  };
  const seen = new IntersectionObserver(
    (entries) => {
      for (const { target, isIntersecting } of entries) {
        if (!isIntersecting) continue;
        seen.unobserve(target);
        const path = made.pictures.get(target) ?? '';
        void turns.run(() => show(target as HTMLImageElement, path));
      }
    },
    { root: scroller, rootMargin: NEAR },
  );
  for (const image of made.pictures.keys()) seen.observe(image);
  return {
    scroller,
    dispose: () => {
      seen.disconnect();
      for (const end of letGo) end();
    },
  };
};
