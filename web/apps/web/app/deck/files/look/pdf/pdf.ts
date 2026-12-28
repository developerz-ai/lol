// A PDF: its pages under each other, drawn as they come into sight, with their words over them to
// select and search. pdf.js reads it in a worker; scripts and forms of a file are never run: the
// part of pdf.js that could is not here.
import type { PDFDocumentProxy, PDFWorker } from 'pdfjs-dist';
import { make } from '../dom';
import { because } from '../errors';
import { scaleOf } from '../scale';
import type { Shown, Viewer } from '../viewer';
import { Extras } from './extras';
import { PdfPage, POINT } from './page';
import { partsOf } from './range';

const MOST = 512 * 1024 * 1024;
/** Each has a box from the start: ten thousand are there in less than a second. */
const MOST_PAGES = 20_000;
const PART = 128 * 1024;
/** Drawn before it is seen, so that nobody scrolls into white. */
const NEAR = '800px 0px';
const LEAST_ZOOM = 0.25;
const MOST_ZOOM = 6;
/** Wider than this a page is not made to fill the window. */
const MOST_FIT = 1.5;
/** After the last step of a zoom the pages are drawn sharp again. */
const SETTLED_MS = 150;

type Library = typeof import('pdfjs-dist');

/** Not the script of a file: what pdf.js ships, from the address of a blob, as a worker wants one. */
const startWorker = (
  { PDFWorker: Starts, VerbosityLevel }: Library,
  workerText: string,
): { readonly worker: PDFWorker; readonly stop: () => void } => {
  const url = URL.createObjectURL(new Blob([workerText], { type: 'text/javascript' }));
  const port = new Worker(url, { type: 'module' });
  const worker = Starts.create({ port, verbosity: VerbosityLevel.ERRORS });
  return {
    worker,
    stop: () => {
      worker.destroy();
      port.terminate();
      URL.revokeObjectURL(url);
    },
  };
};

/** Which page a link of the document means. */
const pageOf = async (pdf: PDFDocumentProxy, to: string | readonly unknown[]): Promise<number> => {
  const place = typeof to === 'string' ? await pdf.getDestination(to) : to;
  const page = place?.[0];
  if (typeof page === 'number') return page + 1;
  return (await pdf.getPageIndex(page as Parameters<PDFDocumentProxy['getPageIndex']>[0])) + 1;
};

/** Not imported above: the server reads every file of the app when it starts, and needs none of it. */
const load = async () => {
  const [library, { default: workerText }] = await Promise.all([
    import('pdfjs-dist'),
    import('pdfjs-dist/build/pdf.worker.min.mjs', { with: { type: 'text' } }),
  ]);
  return { library, workerText };
};

const drawn = async ([stage, hooks]: Parameters<Viewer>, loads: typeof load): Promise<Shown> => {
  const { source, signal, still, t } = stage;
  const size = await source.size();
  if (size > MOST) throw because('tooBig', { most: `${MOST / 1024 ** 2} MB` });
  const [{ library, workerText }, head] = await still(Promise.all([loads(), source.head()]));
  const { getDocument, PDFDataRangeTransport, TextLayer, VerbosityLevel } = library;
  const { worker, stop } = startWorker(library, workerText);
  const range = partsOf(new PDFDataRangeTransport(size, head), source, (error) => {
    if (!signal.aborted) stage.fail(error);
  });
  const isCancelled = (error: unknown): boolean =>
    error instanceof library.RenderingCancelledException;
  const task = getDocument({
    range,
    worker,
    rangeChunkSize: PART,
    // Only what is looked at is read.
    disableAutoFetch: true,
    disableStream: true,
    disableWorkerRendering: true,
    enableXfa: false,
    useWorkerFetch: false,
    BinaryDataFactory: Extras,
    verbosity: VerbosityLevel.ERRORS,
  });
  const end = (): void => {
    void task.destroy();
    // Not after that: a worker that is busy with a page answers late, or never.
    stop();
  };
  let made: PDFDocumentProxy;
  let first: { readonly width: number; readonly height: number };
  try {
    made = await still(task.promise);
    if (made.numPages > MOST_PAGES) throw because('tooLong');
    first = (await still(made.getPage(1))).getViewport({ scale: 1 });
  } catch (error) {
    end();
    throw (error as Error).name === 'PasswordException' ? because('locked') : error;
  }

  const scroller = make('div', 'scroller');
  const column = make('div', 'pages');
  scroller.append(column);
  const pages: readonly PdfPage[] = Array.from(
    { length: made.numPages },
    (_, at) =>
      new PdfPage(made, at + 1, {
        TextLayer,
        link: stage.link,
        go: (to) =>
          void pageOf(made, to).then(
            (number) => pages[number - 1]?.el.scrollIntoView(),
            () => undefined, // a link into nothing
          ),
      }),
  );
  for (const page of pages) page.sized(first);
  column.append(...pages.map(({ el }) => el));
  stage.el.append(scroller);

  const near = new Set<PdfPage>();
  const byElement = new Map<Element, PdfPage>(pages.map((page) => [page.el, page]));
  let [busy, asked] = [false, false];
  let later: ReturnType<typeof setTimeout> | undefined;
  /** One after the other, what is in the middle first. */
  const draw = async (): Promise<void> => {
    asked = true;
    if (busy) return;
    busy = true;
    try {
      while (asked && !signal.aborted) {
        asked = false;
        const middle = scroller.scrollTop + scroller.clientHeight / 2;
        const far = ({ el }: PdfPage) => Math.abs(el.offsetTop + el.offsetHeight / 2 - middle);
        for (const page of [...near].toSorted((a, b) => far(a) - far(b))) {
          await page.draw(scale.now()).catch((error: unknown) => {
            if (!isCancelled(error) && !signal.aborted) throw error;
          });
          // Somebody went on, or changed the zoom: another page may be in the middle now.
          if (asked) break;
        }
      }
    } catch (error) {
      if (!signal.aborted) stage.fail(error);
    } finally {
      busy = false;
    }
  };
  const tell = (): void => {
    const line = scroller.scrollTop + scroller.clientHeight / 2;
    const now = pages.findLast(({ el }) => el.offsetTop <= line)?.number ?? 1;
    stage.facts(t('look.pages', { page: String(now), of: String(pages.length) }));
  };
  const scale = scaleOf({
    scroller,
    least: LEAST_ZOOM,
    most: MOST_ZOOM,
    fitting: () => Math.min(MOST_FIT, scroller.clientWidth / (first.width * POINT)),
    set: (zoom) => {
      column.style.setProperty('--zoom', String(zoom));
      clearTimeout(later);
      later = setTimeout(() => void draw(), SETTLED_MS);
    },
    changed: hooks.changed,
    percent: stage.percent,
  });
  const seen = new IntersectionObserver(
    (entries) => {
      for (const { target, isIntersecting } of entries) {
        const page = byElement.get(target);
        if (page === undefined) continue;
        if (isIntersecting) near.add(page);
        else if (near.delete(page)) page.clear();
      }
      void draw();
    },
    { root: scroller, rootMargin: NEAR },
  );
  scroller.addEventListener('scroll', tell, { passive: true });
  tell();
  for (const { el } of pages) seen.observe(el);
  return {
    zoom: scale.zoom,
    scroller,
    dispose: () => {
      seen.disconnect();
      scale.stop();
      clearTimeout(later);
      for (const page of near) page.clear();
      end();
    },
  };
};

/** With another library in a test, which has no canvas. */
export const pdfBy =
  (loads: typeof load): Viewer =>
  (...given) =>
    drawn(given, loads);

export const pdf = pdfBy(load);
