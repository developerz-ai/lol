// Every picture of the mark that has to be a file: the tab, the app icons, what a chat shows beside
// a link, and the three SVGs of the README and the CLI's site.
// Usage: bun apps/web/dev/pictures.ts     needs Chrome or Chromium; look at them, commit them
//
// Committed and not made by the build: that would put a browser into the image for pictures that
// change with the drawing. A PNG carries the hash of what it was drawn from, and a test fails when
// that has changed.
import { join } from 'node:path';
import { useT } from '@web/i18n';
import {
  INK,
  MARK_BOX,
  type MarkColours,
  MOUTH,
  markShapes,
  ON_DARK,
  ON_LIGHT,
  PAPER,
  scaled,
  TAB,
  tile,
} from '../shared/mark';

const REPO = join(import.meta.dir, '../../../..');
const SITE = join(import.meta.dir, '../site');
const ASSETS = join(SITE, 'assets');

/** What is left of a square under Android's roundest mask is a circle of 80 %. The mark fits in. */
export const MASKED = 0.7;
const ICON = 0.8;

export interface TextFile {
  readonly file: string;
  readonly text: string;
}

export interface Drawing {
  readonly file: string;
  readonly width: number;
  readonly height: number;
  readonly html: string;
}

const logo = (colours: MarkColours): string =>
  `<svg xmlns="http://www.w3.org/2000/svg" viewBox="${MARK_BOX}" role="img" aria-label="lol"><title>lol</title>${markShapes(colours, MOUTH)}</svg>`;

export const vectors = (): readonly TextFile[] => [
  { file: join(ASSETS, 'favicon.svg'), text: `${tile(TAB)}\n` },
  { file: join(REPO, 'docs/assets/mark.svg'), text: `${tile(TAB)}\n` },
  { file: join(REPO, 'docs/assets/logo-dark.svg'), text: `${logo(ON_DARK)}\n` },
  { file: join(REPO, 'docs/assets/logo-light.svg'), text: `${logo(ON_LIGHT)}\n` },
];

const page = (css: string, body: string): string =>
  `<!doctype html><meta charset="utf-8"><style>*{margin:0;box-sizing:border-box}html{overflow:hidden}svg{display:block}${css}</style>${body}`;

const square = (file: string, size: number, svg: string): Drawing => ({
  file,
  width: size,
  height: size,
  html: page(`svg{width:${size}px;height:${size}px}`, svg),
});

/** The sizes a tab, a bookmark and a taskbar ask for, one file. */
const TAB_SIZES = [16, 32, 48] as const;
export const tabs = (): readonly Drawing[] =>
  TAB_SIZES.map((size) => square(`favicon ${size}`, size, tile(TAB)));

const icon = { ground: INK, colours: ON_DARK, mouth: MOUTH } as const;
/** Android paints it in the colours of the phone: only its shape counts, and the mouth is a hole. */
const shapeOnly = (): string =>
  tile({
    ...icon,
    ground: 'none',
    place: scaled(MASKED),
    colours: { ...ON_DARK, face: PAPER, mouth: INK },
  })
    .replace('<g transform', '<mask id="m"><g transform')
    .replace('</svg>', `</mask><rect width="16" height="16" fill="${PAPER}" mask="url(#m)"/></svg>`)
    .replaceAll(`fill="${INK}"`, 'fill="#000"');

export const icons = (): readonly Drawing[] => [
  // Cut by iOS, so it goes to the edge: the framework makes the apple-touch-icons from it.
  square(join(SITE, 'icon.png'), 1024, tile({ ...icon, corner: 0, place: scaled(ICON) })),
  ...[192, 512].flatMap((size) => [
    square(join(ASSETS, `icon-${size}.png`), size, tile({ ...icon, place: scaled(ICON) })),
    square(
      join(ASSETS, `icon-maskable-${size}.png`),
      size,
      tile({ ...icon, corner: 0, place: scaled(MASKED) }),
    ),
  ]),
  square(join(ASSETS, 'icon-mono-512.png'), 512, shapeOnly()),
];

export const card = async (): Promise<Drawing> => {
  const t = useT();
  const phone = await Bun.file(join(ASSETS, 'deck-phone-dark.webp')).bytes();
  return {
    file: join(ASSETS, 'og.png'),
    width: 1200,
    height: 630,
    html: page(
      'body{position:relative;height:630px;background:#131317;color:#fafafc;font-family:Inter,Roboto,sans-serif}' +
        'svg{position:absolute;left:80px;top:80px;height:132px}' +
        'h1{position:absolute;left:80px;bottom:72px;width:650px;font-size:64px;line-height:1.1;letter-spacing:-.03em;font-weight:700}' +
        'span{display:block;text-wrap:balance}' +
        'img{position:absolute;left:780px;top:80px;width:340px;border:1px solid #42424d;border-radius:28px}',
      `${logo(ON_DARK)}<h1><span>${t('hub.home.headline')}</span><span>${t('hub.home.headlineYou')}</span></h1><img src="data:image/webp;base64,${phone.toBase64()}" alt="">`,
    ),
  };
};

export const hashOf = (html: string): string =>
  new Bun.CryptoHasher('sha256').update(html).digest('hex').slice(0, 16);

/** A PNG with a text chunk behind its header, which is always the first and ends at byte 33. */
export function stamped(png: Uint8Array, text: string): Uint8Array {
  const body = Buffer.from(`tEXtSource\0${text}`, 'latin1');
  const chunk = Buffer.alloc(body.length + 8);
  chunk.writeUInt32BE(body.length - 4, 0);
  body.copy(chunk, 4);
  chunk.writeUInt32BE(Bun.hash.crc32(body), body.length + 4);
  return Buffer.concat([png.subarray(0, 33), chunk, png.subarray(33)]);
}

/** Several PNGs as one `.ico`: a directory of 16 bytes for each, then the files as they are. */
export function ico(
  pngs: readonly { readonly size: number; readonly png: Uint8Array }[],
): Uint8Array {
  const head = Buffer.alloc(6 + 16 * pngs.length);
  head.writeUInt16LE(1, 2);
  head.writeUInt16LE(pngs.length, 4);
  let offset = head.length;
  pngs.forEach(({ size, png }, index) => {
    const entry = 6 + 16 * index;
    head.writeUInt8(size % 256, entry);
    head.writeUInt8(size % 256, entry + 1);
    head.writeUInt16LE(1, entry + 4);
    head.writeUInt16LE(32, entry + 6);
    head.writeUInt32LE(png.length, entry + 8);
    head.writeUInt32LE(offset, entry + 12);
    offset += png.length;
  });
  return Buffer.concat([head, ...pngs.map(({ png }) => png)]);
}

async function draw({ width, height, html }: Drawing): Promise<Uint8Array> {
  // A window of 16 px never paints.
  const window = { width: Math.max(width, 200), height: Math.max(height, 200) };
  await using view = new Bun.WebView({ ...window, backend: 'chrome' });
  await view.navigate(`data:text/html;base64,${Buffer.from(html).toBase64()}`);
  // The size of the window has its frame in it; the picture's is that of the page.
  await view.cdp('Emulation.setDeviceMetricsOverride', {
    width,
    height,
    deviceScaleFactor: 1,
    mobile: false,
  });
  // Round corners are holes, not white.
  await view.cdp('Emulation.setDefaultBackgroundColorOverride', {
    color: { r: 0, g: 0, b: 0, a: 0 },
  });
  const shot = await view.screenshot({ format: 'png' });
  return stamped(new Uint8Array(await new Response(shot).arrayBuffer()), hashOf(html));
}

if (import.meta.main) {
  const said = (file: string, bytes: number) =>
    process.stdout.write(`${(bytes / 1024).toFixed(1).padStart(6)} kB  ${file}\n`);
  for (const { file, text } of vectors()) said(file, await Bun.write(file, text));
  for (const drawing of [...icons(), await card()]) {
    said(drawing.file, await Bun.write(drawing.file, await draw(drawing)));
  }
  const pngs = [];
  for (const drawing of tabs()) pngs.push({ size: drawing.width, png: await draw(drawing) });
  const favicon = join(SITE, 'favicon.ico');
  said(favicon, await Bun.write(favicon, ico(pngs)));
}
