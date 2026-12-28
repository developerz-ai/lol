// One page of a PDF: a box of its size from the start, and drawn while it is near enough to be seen.
// What is far away gives its picture back, or a long document fills the memory of a phone.
import type {
  PageViewport,
  PDFDocumentProxy,
  PDFPageProxy,
  RenderTask,
  TextLayer,
} from 'pdfjs-dist';
import { make } from '../dom';
import { holdSelection } from './select';

/** CSS pixels for a point of a PDF, at 100 %. */
export const POINT = 96 / 72;
/** A phone's browser draws nothing on a canvas that has more pixels. */
const MOST_PIXELS = 16_000_000;

export interface PageHooks {
  /** Of pdf.js: the words of a page, each at its place. */
  readonly TextLayer: typeof TextLayer;
  /** A link to somewhere else. */
  link(address: string): void;
  /** To another place in the document. */
  go(to: string | readonly unknown[]): void;
}

interface Drawn {
  readonly scale: number;
  readonly canvas: HTMLCanvasElement;
}

export class PdfPage {
  readonly el = make('div', 'page');
  #page: Promise<PDFPageProxy> | undefined;
  #drawn: Drawn | undefined;
  #task: RenderTask | undefined;
  /** The last drawing that was begun; none any more once the page is out of sight. */
  #turn: object | undefined;
  #words: TextLayer | undefined;
  #shown = new AbortController();

  constructor(
    private readonly pdf: PDFDocumentProxy,
    readonly number: number,
    private readonly hooks: PageHooks,
  ) {}

  /** In points, as a guess before the page itself was read. */
  sized({ width, height }: { readonly width: number; readonly height: number }): void {
    this.el.style.setProperty('--width', `${width * POINT}px`);
    this.el.style.setProperty('--height', `${height * POINT}px`);
  }

  read(): Promise<PDFPageProxy> {
    this.#page ??= this.pdf.getPage(this.number);
    return this.#page;
  }

  /** Draws it for this zoom; what was drawn for another one stays in sight until then. */
  async draw(zoom: number): Promise<void> {
    if (this.#drawn?.scale === zoom) return;
    this.#task?.cancel();
    const turn = {};
    this.#turn = turn;
    const page = await this.read();
    if (this.#turn !== turn) return;
    const whole = page.getViewport({ scale: 1 });
    this.sized(whole);
    const sharp = Math.min(
      devicePixelRatio * zoom * POINT,
      Math.sqrt(MOST_PIXELS / (whole.width * whole.height)),
    );
    const canvas = make('canvas', 'sheet');
    const viewport = page.getViewport({ scale: sharp });
    canvas.width = Math.floor(viewport.width);
    canvas.height = Math.floor(viewport.height);
    const task = page.render({ canvas, viewport });
    this.#task = task;
    await task.promise;
    if (this.#turn !== turn) return;
    this.#letGo();
    this.#drawn = { scale: zoom, canvas };
    this.el.prepend(canvas);
    if (this.#words === undefined) await this.#overlay(page, page.getViewport({ scale: POINT }));
  }

  /** The words to select, and the links, over the picture. They grow with it by themselves. */
  async #overlay(page: PDFPageProxy, viewport: PageViewport): Promise<void> {
    const container = make('div', 'words');
    const words = new this.hooks.TextLayer({
      textContentSource: page.streamTextContent(),
      container,
      viewport,
    });
    this.#words = words;
    await words.render();
    const links = await page.getAnnotations({ intent: 'display' });
    if (this.#words !== words) return;
    const floor = make('div', 'floor');
    container.append(floor);
    this.#shown = new AbortController();
    holdSelection(container, floor, this.#shown.signal);
    this.el.append(container, ...links.flatMap((one) => this.#linkOf(one, viewport)));
  }

  #linkOf(
    one: {
      readonly subtype?: string;
      readonly url?: string;
      readonly dest?: string | readonly unknown[] | null;
      readonly rect: readonly number[];
    },
    viewport: PageViewport,
  ): readonly HTMLElement[] {
    const { url, dest } = one;
    if (one.subtype !== 'Link' || (url === undefined && !dest)) return [];
    const [left = 0, bottom = 0, right = 0, top = 0] = one.rect;
    const [x1 = 0, y1 = 0] = viewport.convertToViewportPoint(left, bottom);
    const [x2 = 0, y2 = 0] = viewport.convertToViewportPoint(right, top);
    const spot = make('button', 'spot');
    spot.type = 'button';
    spot.title = url ?? '';
    spot.setAttribute('aria-label', url ?? '#');
    const share = (value: number, of: number): string => `${(100 * value) / of}%`;
    spot.style.insetInlineStart = share(Math.min(x1, x2), viewport.width);
    spot.style.insetBlockStart = share(Math.min(y1, y2), viewport.height);
    spot.style.inlineSize = share(Math.abs(x2 - x1), viewport.width);
    spot.style.blockSize = share(Math.abs(y2 - y1), viewport.height);
    spot.addEventListener('click', () =>
      url === undefined ? this.hooks.go(dest ?? '') : this.hooks.link(url),
    );
    return [spot];
  }

  #letGo(): void {
    const canvas = this.#drawn?.canvas;
    this.#drawn = undefined;
    if (canvas === undefined) return;
    canvas.remove();
    // Without this some browsers keep the pixels until much later.
    canvas.width = 0;
    canvas.height = 0;
  }

  /** It is far from what is in sight. */
  clear(): void {
    this.#turn = undefined;
    this.#task?.cancel();
    this.#task = undefined;
    this.#words?.cancel();
    this.#words = undefined;
    this.#shown.abort();
    this.#letGo();
    this.el.replaceChildren();
  }
}
