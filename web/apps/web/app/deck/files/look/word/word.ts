// A Word file as pages, in a place of its own: its styles are not the deck's. What is in the zip is
// unpacked here and counted, before the library sees it: that works on the thread of the page, and
// the page stands still until it is through.
import { make } from '../dom';
import { because } from '../errors';
import { scaleOf } from '../scale';
import { sniff } from '../sniff';
import type { Shown, Viewer } from '../viewer';
import { here, openZip, zipOf } from '../zip';
import { isBounded } from './bounds';
import { css as ours } from './paper.gen';
import { makerFor } from './safe';

const MOST = 32 * 1024 * 1024;
/** Unpacked, all together. */
const MOST_INSIDE = 128 * 1024 * 1024;
/** Of that, what can be read as XML. Some 500 pages. */
const MOST_TEXT = 8 * 1024 * 1024;
const LEAST = 0.25;
const LARGEST = 4;

/** By how it begins, and not by its name: the library reads whatever the file says is a part of it. */
const isXml = (bytes: Uint8Array): boolean =>
  /^\s*(?:<|$)/.test(new TextDecoder().decode(bytes.subarray(0, 4096)));

/** Not imported above: the server reads every file of the app when it starts, and needs none of it. */
const load = () => import('docx-preview');

const drawn = async (
  [stage, hooks]: Parameters<Viewer>,
  loads: () => Promise<Pick<typeof import('docx-preview'), 'parseAsync' | 'renderDocument'>>,
): Promise<Shown> => {
  const { source, still } = stage;
  const { called } = sniff(await source.head());
  if (called === 'Office 97–2003') throw because('oldWord');
  const [{ parseAsync, renderDocument }, packed] = await still(
    Promise.all([loads(), source.whole(MOST, stage.progress)]),
  );
  const zip = await openZip(here(packed));
  let left = MOST_INSIDE;
  let text = MOST_TEXT;
  const files: (readonly [string, Uint8Array])[] = [];
  for (const entry of zip.entries) {
    if (entry.name.endsWith('/')) continue;
    const bytes = await still(zip.unpack(entry, left));
    left -= bytes.length;
    if (isXml(bytes)) {
      text -= bytes.length;
      if (text < 0 || !isBounded(new TextDecoder().decode(bytes))) throw because('tooLong');
    }
    files.push([entry.name, bytes]);
  }
  const { h, css } = makerFor(stage.t('look.type.image'), stage.link);
  const options = {
    className: 'docx',
    // Its own fonts would have to be loaded from its bytes, which this page does not allow.
    ignoreFonts: true,
    // A page of another kind in the file, which would be shown in a frame.
    renderAltChunks: false,
    useBase64URL: true,
    // A browser reads past the first line of a file by itself; the library looks for it with a pattern
    // that does not end where there are many.
    trimXmlDeclaration: false,
    h: h as never,
  };
  const parsed = await still(parseAsync(zipOf(files), options));
  const nodes = await still(renderDocument(parsed, options));

  const scroller = make('div', 'scroller');
  const paper = make('div', 'paper');
  const shadow = paper.attachShadow({ mode: 'open' });
  const sheet = new CSSStyleSheet();
  sheet.replaceSync([...css, ours].join('\n'));
  shadow.adoptedStyleSheets = [sheet];
  shadow.append(...nodes);
  scroller.append(paper);
  stage.el.append(scroller);

  const widest = (): number =>
    Math.max(
      1,
      ...[...shadow.querySelectorAll<HTMLElement>('section')].map((each) => each.offsetWidth),
    );
  const scale = scaleOf({
    scroller,
    least: LEAST,
    most: LARGEST,
    fitting: () => Math.min(1, scroller.clientWidth / widest()),
    set: (zoom) => {
      paper.style.zoom = String(zoom);
    },
    changed: hooks.changed,
    percent: stage.percent,
  });
  return { zoom: scale.zoom, scroller, dispose: scale.stop };
};

/** With another library in a test, which has no parser for its XML. */
export const wordBy =
  (loads: Parameters<typeof drawn>[1]): Viewer =>
  (...given) =>
    drawn(given, loads);

export const word = wordBy(load);
