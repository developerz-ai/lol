// Does a letter that is shown ahead of the server's answer stand where xterm draws the real one,
// and the cursor behind the last of them?
// Usage: bun apps/web/dev/letters-in-place.ts     needs Chrome or Chromium; after each new xterm
import { mkdtemp, rm } from 'node:fs/promises';
import { join } from 'node:path';
import { compileStylesheet } from '@ultimat3/render/server';

const RATIOS = [1, 1.25, 1.5, 1.75, 2, 2.625, 3];
const SIZES = [13, 14, 16];
const ROWS = [1, 20, 38];
/** Of a pixel, on average: the edges of letters in one place differ in their grey, up to 0.21. */
const SAME = 0.4;

/** What runs in the page: a real xterm on the graphics card, and the letters over it. */
const PAGE = `
import { Terminal } from '@xterm/xterm';
import { WebglAddon } from '@xterm/addon-webgl';
import { lettersAhead } from '${join(import.meta.dir, '../app/deck/term/ahead')}';
const read = async (shot, x, y, w, h) => {
  const image = await createImageBitmap(await (await fetch('data:image/png;base64,' + shot)).blob());
  const pen = new OffscreenCanvas(w, h).getContext('2d');
  pen.drawImage(image, -x, -y);
  const { data } = pen.getImageData(0, 0, w, h);
  let sum = 0, down = 0, right = 0;
  const blue = new Array(w).fill(0); // the cursor, the letters are white
  for (let at = 0; at < w * h; at += 1) {
    const ink = data[at * 4] > 40 ? data[at * 4] : 0;
    sum += ink; down += ink * Math.floor(at / w); right += ink * (at % w);
    // The edge of a letter can be blue too, but not so much.
    if (ink === 0 && data[at * 4 + 2] - data[at * 4 + 1] > 200) blue[at % w] += 1;
  }
  return [down / sum, right / sum, blue.findIndex((rows) => rows > h / 2)];
};
window.start = async (fontSize, row, name) => {
  document.body.innerHTML = '<div class="' + name + '" style="position:absolute;inset:0"></div>';
  const el = document.body.firstChild;
  const theme = { background: '#000000', foreground: '#ffffff', cursor: '#0000ff' };
  const terminal = new Terminal({ allowProposedApi: true, cursorStyle: 'bar', cursorWidth: 1, fontFamily: 'monospace', fontSize, lineHeight: 1.2, rows: 40, cols: 80, theme });
  terminal.open(el);
  terminal.loadAddon(new WebglAddon());
  const screen = () => el.querySelector('.xterm-screen');
  let clock = 0;
  const card = () => ({ ratio: devicePixelRatio, height: screen().querySelector('canvas:not([class])').height });
  const ahead = lettersAhead(terminal, document, screen, () => clock, () => () => undefined, card);
  const put = (text) => new Promise((done) => terminal.write(text, () => { ahead.drawn(); done(); }));
  await put('one\\r\\n'.repeat(row) + '$ ');
  for (const letter of 'abc') { ahead.typed(letter); clock += 200; await put(letter); }
  window.early = () => { ahead.typed('g'); ahead.typed('h'); };
  window.real = async () => { clock += 200; await put('gh'); };
  window.moved = async (before, after) => {
    const box = screen().getBoundingClientRect();
    const [w, h] = [(box.width / 80) * devicePixelRatio, (box.height / 40) * devicePixelRatio];
    const [x, y] = [box.left * devicePixelRatio + 5 * w, box.top * devicePixelRatio + row * h];
    const cells = [Math.round(x), Math.round(y), Math.ceil(3 * w), Math.floor(h)];
    const [a, b] = [await read(before, ...cells), await read(after, ...cells)];
    return [b[0] - a[0], b[1] - a[1], a[2] < 0 ? NaN : a[2] - 2 * w];
  };
};`;

/** One Chrome per ratio: it has one for all of its pages. */
const measure = async (ratio: number, page: string, name: string): Promise<number> => {
  const argv = [
    '--use-angle=swiftshader',
    '--enable-unsafe-swiftshader',
    `--force-device-scale-factor=${ratio}`,
  ];
  await using view = new Bun.WebView({
    width: 1000,
    height: 1000,
    backend: { type: 'chrome', argv },
  });
  const shot = () => view.screenshot({ encoding: 'base64', format: 'png' });
  let hops = 0;
  for (const size of SIZES) {
    for (const row of ROWS) {
      await view.navigate(`${page}?${size}-${row}`);
      await view.evaluate(`start(${size}, ${row}, '${name}')`);
      await Bun.sleep(80);
      await view.evaluate('early()');
      await Bun.sleep(60);
      const early = await shot();
      await view.evaluate('real()');
      await Bun.sleep(100);
      const [down = NaN, right = NaN, cursor = NaN] = await view.evaluate<number[]>(
        `moved('${early}', '${await shot()}')`,
      );
      if (Math.abs(down) < SAME && Math.abs(right) < SAME && Math.abs(cursor) < 2) continue;
      hops += 1;
      console.log(
        `${ratio} pixels a point, size ${size}, row ${row}: ${down} down, ${right} right, the cursor ${cursor} off`,
      );
    }
  }
  return hops;
};

const [only] = process.argv.slice(2);
if (only === undefined) {
  const runs = RATIOS.map((ratio) =>
    Bun.spawn(['bun', import.meta.path, `${ratio}`], { stdout: 'inherit', stderr: 'inherit' }),
  );
  const red = (await Promise.all(runs.map((run) => run.exited))).filter((code) => code !== 0);
  console.log(red.length === 0 ? 'every letter stays where it is' : 'letters hop');
  process.exitCode = red.length === 0 ? 0 : 1;
} else {
  const dir = await mkdtemp(join(import.meta.dir, '../node_modules/.letters-'));
  try {
    await Bun.write(join(dir, 'page.ts'), PAGE);
    const built = await Bun.build({ entrypoints: [join(dir, 'page.ts')], target: 'browser' });
    const script = await built.outputs[0]?.text();
    const sheet = join(import.meta.dir, '../app/deck/term/terminal.module.scss');
    const { css, classes } = compileStylesheet(sheet, await Bun.file(sheet).text());
    const html = `<!doctype html><style>*{box-sizing:border-box}body{margin:0;background:#000}${css}</style><body></body><script type="module" src="/page.js"></script>`;
    using server = Bun.serve({
      port: 0,
      fetch: (request) =>
        new URL(request.url).pathname === '/page.js'
          ? new Response(script, { headers: { 'content-type': 'text/javascript' } })
          : new Response(html, { headers: { 'content-type': 'text/html' } }),
    });
    process.exitCode =
      (await measure(Number(only), `${server.url}`, classes.screen ?? '')) === 0 ? 0 : 1;
  } finally {
    await rm(dir, { recursive: true, force: true });
  }
}
