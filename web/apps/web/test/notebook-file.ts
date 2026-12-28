// Notebooks put together cell by cell, one that has every kind of cell and output, and what is drawn of them.
import { expect } from '@ultimat3/testing';
import { drawing, picture } from '../../../packages/relay/dev/samples/make';
import { notebook } from '../app/deck/files/look/notebook/notebook';
import { styles } from '../app/deck/files/look/styles.gen';
import { aStage } from '../app/deck/files/look/testing/file';
import { aPage, El, type FakePage } from '../app/deck/files/look/testing/page';

type Loose = Readonly<Record<string, unknown>>;

export const PNG = Buffer.from(picture()).toString('base64');
export const SVG = new TextDecoder().decode(drawing());

export const code = (
  source: unknown,
  outputs: readonly unknown[] = [],
  run: number | null = 1,
) => ({
  cell_type: 'code',
  execution_count: run,
  metadata: {},
  source,
  outputs,
});
export const words = (source: unknown, attachments?: Loose) => ({
  cell_type: 'markdown',
  metadata: {},
  source,
  ...(attachments === undefined ? {} : { attachments }),
});
export const gave = (data: Loose, metadata: Loose = {}) => ({
  output_type: 'display_data',
  data,
  metadata,
});
export const printed = (text: unknown, name = 'stdout') => ({ output_type: 'stream', name, text });

export const PYTHON = {
  language_info: { name: 'python', version: '3.12.3', file_extension: '.py' },
};
export const bookOf = (cells: readonly unknown[], metadata: Loose = PYTHON): string =>
  JSON.stringify({ cells, metadata, nbformat: 4, nbformat_minor: 5 });

export const pageHere = (more = {}): FakePage => aPage({ HTMLElement: El, ...more });
export const drawn = async (text: string, more: Readonly<Record<string, Uint8Array>> = {}) => {
  const at = aStage('/srv/a/b.ipynb', { ...more, '/srv/a/b.ipynb': text });
  const shown = await notebook(at.stage, at.hooks);
  const [scroller] = at.el.children as El[];
  const [page] = (scroller?.children ?? []) as El[];
  if (page === undefined) expect.unreachable('nothing was drawn');
  const texts = (tag: string) => page.all(tag).map(({ textContent }) => textContent);
  const inside = (name: keyof typeof styles, el: El = page): El[] =>
    el.children.flatMap((child) =>
      typeof child === 'string'
        ? []
        : [...(child.className === styles[name] ? [child] : []), ...inside(name, child)],
    );
  return { ...at, shown, page, texts, inside };
};
/** What stands under one cell that gave this. */
export const under = async (...outputs: readonly unknown[]) => {
  const it = await drawn(bookOf([code('a', outputs)]));
  const [came] = it.inside('came');
  return { ...it, came: came ?? new El('div') };
};
/** Waits until it is so, and fails the test when it never is. */
export const until = async (is: () => boolean): Promise<void> => {
  for (let left = 400; left > 0 && !is(); left -= 1) await Bun.sleep(5);
  expect(is()).toBe(true);
};

export const FULL = {
  cells: [
    words(['# A\n', '![a](attachment:a.png) $x$ [b](c.md)'], { 'a.png': { 'image/png': PNG } }),
    code(
      ['a = 1\n', 'a'],
      [
        printed(['one\n', 'two\r']),
        printed('three', 'stderr'),
        gave({ 'image/png': PNG, 'text/plain': ['a'] }, { 'image/png': { width: 4, height: 4 } }),
        gave({ 'image/svg+xml': SVG }, { needs_background: 'light' }),
        gave({ 'text/html': ['<table>', '<td>1</table>'], 'text/plain': 'a' }),
        gave({ 'text/markdown': '*a*' }),
        gave({ 'application/json': { a: [1] } }),
        gave({ 'text/latex': '$x$' }),
        { output_type: 'error', ename: 'E', evalue: 'why', traceback: ['a', 'b'] },
      ],
    ),
    { cell_type: 'heading', level: 2, source: 'a' },
    { cell_type: 'raw', metadata: {}, source: 'a' },
  ],
  metadata: { ...PYTHON, kernelspec: { language: 'python', name: 'python3' } },
  nbformat: 4,
  nbformat_minor: 5,
};
