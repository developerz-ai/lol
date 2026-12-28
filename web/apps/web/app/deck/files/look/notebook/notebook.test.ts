// A notebook as it is drawn: each kind of cell and of output, what may not run, and what is too much.
import { expect, test } from '@ultimat3/testing';
import { again } from '../../../../../../../packages/relay/dev/samples/hostile';
import { drawing, picture } from '../../../../../../../packages/relay/dev/samples/make';
import { codeIn } from '../errors';
import { styles } from '../styles.gen';
import { aStage } from '../testing/file';
import { aPage, El, type FakePage } from '../testing/page';
import { notebook } from './notebook';

type Loose = Readonly<Record<string, unknown>>;

const PNG = Buffer.from(picture()).toString('base64');
const SVG = new TextDecoder().decode(drawing());

const code = (source: unknown, outputs: readonly unknown[] = [], run: number | null = 1) => ({
  cell_type: 'code',
  execution_count: run,
  metadata: {},
  source,
  outputs,
});
const words = (source: unknown, attachments?: Loose) => ({
  cell_type: 'markdown',
  metadata: {},
  source,
  ...(attachments === undefined ? {} : { attachments }),
});
const gave = (data: Loose, metadata: Loose = {}) => ({
  output_type: 'display_data',
  data,
  metadata,
});
const printed = (text: unknown, name = 'stdout') => ({ output_type: 'stream', name, text });

const PYTHON = { language_info: { name: 'python', version: '3.12.3', file_extension: '.py' } };
const bookOf = (cells: readonly unknown[], metadata: Loose = PYTHON): string =>
  JSON.stringify({ cells, metadata, nbformat: 4, nbformat_minor: 5 });

const pageHere = (more = {}): FakePage => aPage({ HTMLElement: El, ...more });
const drawn = async (text: string, more: Readonly<Record<string, Uint8Array>> = {}) => {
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
const under = async (...outputs: readonly unknown[]) => {
  const it = await drawn(bookOf([code('a', outputs)]));
  const [came] = it.inside('came');
  return { ...it, came: came ?? new El('div') };
};
const until = async (is: () => boolean): Promise<void> => {
  for (let left = 400; left > 0 && !is(); left -= 1) await Bun.sleep(5);
};

test('what is no notebook is said to be broken, and an empty file is an empty one', async () => {
  using _ = pageHere();
  for (const text of ['{"cells"', '[]', '{"nbformat":4}', 'import this']) {
    const why = await drawn(text).then(() => undefined, codeIn);
    expect([text, why]).toEqual([text, 'broken']);
  }
  for (const text of ['', '\n', bookOf([]), bookOf([code('')])]) {
    expect((await drawn(text)).page.textContent).toBe('It has nothing in it.');
  }
});

test('a larger one is not even asked for', async () => {
  using _ = pageHere();
  const at = aStage('/a.ipynb', {});
  Object.assign(at.stage.source, { size: async () => 64 * 1024 * 1024 + 1 });
  const why = await notebook(at.stage, at.hooks).then(() => undefined, codeIn);
  expect([why, at.asked.length]).toEqual(['tooBig', 0]);
});

test('cells one under the other, with their numbers and in the colours of the language', async () => {
  using _ = pageHere();
  const it = await drawn(
    bookOf([
      words(['# One\n', '\n', 'See [two](#two) and `x`.']),
      code(['def f(a):\n', '    return a'], [], 12),
      words('## Two\n<script>ran = true</script>'),
      code('f(1)', [], null),
      { cell_type: 'raw', metadata: {}, source: '*as* it is' },
      code('', []),
    ]),
  );
  expect(it.told.facts).toBe('6 cells · Python 3.12.3');
  expect(it.texts('h3')).toEqual(['One']);
  expect(it.inside('run').map(({ textContent }) => textContent)).toEqual(['[12]', '[ ]']);
  expect(it.texts('pre')).toEqual(['def f(a):\n    return a', 'f(1)', '*as* it is']);
  expect(it.page.all('pre')[0]?.all('span').length).toBeGreaterThan(1);
  expect(it.page.all('script')).toEqual([]);
  expect(it.page.textContent).toContain('<script>ran = true</script>');
  it.page.all('a')[0]?.fire('click');
  expect(it.page.all('h4')[0]?.scrolledTo).toBe(true);
  expect(it.shown.scroller).toBe(it.el.children[0] as never);
});

test('a notebook of the third format', async () => {
  using _ = pageHere();
  const it = await drawn(
    JSON.stringify({
      nbformat: 3,
      worksheets: [
        {
          cells: [
            { cell_type: 'heading', level: 1, source: 'Old' },
            {
              cell_type: 'code',
              input: 'print 1',
              language: 'python',
              prompt_number: 4,
              outputs: [
                { output_type: 'stream', stream: 'stdout', text: '1' },
                { output_type: 'pyout', text: 'x', html: '<b>x</b>' },
                { output_type: 'pyerr', ename: 'E', evalue: 'why', traceback: [] },
              ],
            },
          ],
        },
      ],
    }),
  );
  expect(it.told.facts).toBe('2 cells · Python');
  expect(it.page.textContent).toBe('Old[4]print 1Copy1xE: why');
});

test('one cell without a language says how many there are and no more', async () => {
  using _ = pageHere();
  expect((await drawn(bookOf([words('a')], {}))).told.facts).toBe('1 cell');
});

test('what was printed, the channel for errors told apart, and a bar as it stood last', async () => {
  using _ = pageHere();
  const it = await under(
    printed(['one\n', '\u001b[1mtwo\u001b[0m\n']),
    printed('three\n'),
    printed('\r 10%|#', 'stderr'),
    printed('\r 90%|####', 'stderr'),
    printed('four'),
    printed('\n  \n'),
  );
  const texts = it.came.children.map((child) => (child as El).textContent);
  expect(texts).toEqual(['one\ntwo\nthree', 'stderr 90%|####', 'four']);
  expect(it.inside('aside')).toHaveLength(1);
});

test('an error has its name, its message and the way to it, without the colours', async () => {
  using _ = pageHere();
  const it = await under(
    {
      output_type: 'error',
      ename: 'KeyError',
      evalue: "'<b>'",
      traceback: ['\u001b[0;31mKeyError\u001b[0m   Traceback', '----> 1 a'],
    },
    { output_type: 'error' },
  );
  expect(it.came.all('pre').map(({ textContent }) => textContent)).toEqual([
    "KeyError: '<b>'",
    'KeyError   Traceback\n----> 1 a',
  ]);
  expect(it.inside('aside').map(({ dataset }) => dataset.is)).toEqual(['error']);
});

test('a long output is folded, and its button shows the rest', async () => {
  using _ = pageHere();
  const lines = Array.from({ length: 41 }, (_, at) => `line ${at}`);
  const it = await under(printed(`${lines.slice(0, 40).join('\n')}\n`));
  expect(it.came.all('button')).toEqual([]);
  const long = await under(printed(lines.join('\n')), printed('a'.repeat(9_000), 'stderr'));
  const [pre, wide] = long.came.all('pre');
  const [more, all] = long.came.all('button');
  expect(pre?.textContent).toBe(lines.slice(0, 40).join('\n'));
  expect(wide?.textContent.length).toBe(8_000);
  expect([more?.textContent, all?.textContent]).toEqual(['Show all 41 lines', 'Show all of it']);
  more?.fire('click');
  all?.fire('click');
  expect(pre?.textContent).toBe(lines.join('\n'));
  expect(wide?.textContent.length).toBe(9_000);
  expect([long.came.all('button').length, document.activeElement === (wide as never)]).toEqual([
    0,
    true,
  ]);
  expect(long.inside('note').map(({ textContent }) => textContent)).toEqual(['stderr']);
});

test('one that no page can hold is not said to be all of it when it is unfolded', async () => {
  using _ = pageHere();
  const it = await under(printed('a\n'.repeat(30_000)));
  it.came.all('button')[0]?.fire('click');
  expect(it.came.all('pre')[0]?.textContent.length).toBe(39_999);
  expect(it.inside('note').map(({ textContent }) => textContent)).toEqual([
    'The rest is not shown here, there is too much of it. You can download the file.',
  ]);
});

test('pictures of the file itself, each when it comes near', async () => {
  using now = pageHere();
  const it = await under(
    gave(
      { 'image/png': PNG, 'text/plain': '<Figure size 640x480>' },
      { 'image/png': { width: 320.4, height: 100 }, needs_background: 'dark' },
    ),
    // As its lines, and before a type that is worse.
    gave({ 'image/jpeg': PNG.match(/.{1,76}/g)?.map((line) => `${line}\n`), 'text/html': 'a' }),
    gave({ 'image/svg+xml': [SVG] }),
    gave({ 'image/png': 'no base64!' }),
    gave({ 'image/gif': Buffer.from('<html><script>').toString('base64') }),
  );
  const images = it.came.all('img');
  expect(images.map(({ alt, width, src }) => [alt, width, src])).toEqual([
    ['<Figure size 640x480>', 320, undefined],
    ['Picture', undefined, undefined],
    ['Picture', undefined, undefined],
    ['Picture', undefined, undefined],
    ['Picture', undefined, undefined],
  ]);
  expect(images[0]?.dataset.on).toBe('dark');
  now.sight(images, true);
  await until(() => it.came.all('img').length === 3 && images[2]?.src !== undefined);
  expect(it.came.all('img')).toEqual(images.slice(0, 3));
  const [first, second, third] = images.map(({ src }) => String(src));
  const blob = now.urls.get(first ?? '');
  expect([blob?.type, blob?.size]).toEqual(['image/png', picture().length]);
  expect(now.urls.get(second ?? '')?.size).toBe(picture().length);
  expect(third).toStartWith('data:image/svg+xml;charset=utf-8,');
  expect(it.came.textContent).toBe('A picture that cannot be shown here.'.repeat(2));
  it.shown.dispose();
  expect([now.urls.size, now.watching()]).toEqual([0, 0]);
});

test('a drawing with a script is a picture, in which none runs, and one without an end is none', async () => {
  using now = pageHere();
  const script = '<svg xmlns="http://www.w3.org/2000/svg"><script>ran()</script><rect/></svg>';
  const it = await under(
    gave({ 'image/svg+xml': script }),
    gave({ 'image/svg+xml': new TextDecoder().decode(again()) }),
    // By its type it is a picture, and it would be a page.
    gave({ 'image/png': script }),
  );
  const images = it.came.all('img');
  now.sight(images, true);
  await until(() => it.came.all('img').length === 1 && images[0]?.src !== undefined);
  expect(it.came.all('img')).toEqual(images.slice(0, 1));
  expect(String(images[0]?.src)).toBe(
    `data:image/svg+xml;charset=utf-8,${encodeURIComponent(script)}`,
  );
  expect([now.urls.size, it.page.all('svg').length, it.page.all('script').length]).toEqual([
    0, 0, 0,
  ]);
});

test('pictures that a cell brings with it, those beside the notebook, and none of the net', async () => {
  using now = pageHere();
  const it = await drawn(
    bookOf([
      words(
        `![a](attachment:my%20plot.png) ![a](attachment:my%20plot.png) ![b](attachment:100%.svg)
![c](data:image/png;base64,${PNG}) ![d](hills.png) ![e](https://a.example/e.png)
![f](attachment:gone.png) ![](attachment:constructor) ![g](attachment:broken.png)`,
        {
          'my plot.png': { 'image/png': PNG },
          '100%.svg': { 'image/svg+xml': SVG },
          'broken.png': { 'image/png': 'AAAA' },
        },
      ),
      // Those of the cell before are none of this one's.
      words('![h](attachment:my%20plot.png)'),
    ]),
    { '/srv/a/hills.png': picture() },
  );
  const images = it.page.all('img');
  expect(images.map(({ alt }) => alt)).toEqual(['a', 'a', 'b', 'c', 'd', 'g']);
  now.sight(images, true);
  await until(() => it.page.all('img').length === 5 && images[4]?.src !== undefined);
  expect(it.page.all('img').map(({ src }) => String(src).slice(0, 5))).toEqual([
    'blob:',
    'blob:',
    'data:',
    'blob:',
    'blob:',
  ]);
  expect(it.page.textContent).toContain('f attachment:constructor g');
  expect(it.texts('a')).toEqual(['e']);
  expect(it.inside('written')[1]?.textContent).toBe('h');
});

test('links in a cell go to files here or ask first, and a script is none', async () => {
  using _ = pageHere();
  const it = await drawn(
    bookOf([
      words('[a](javascript:run()) [b](data.csv) [c](https://a.example/) [d](attachment:x)'),
    ]),
  );
  const links = it.page.all('a');
  expect(links.map(({ textContent, href }) => [textContent, href])).toEqual([
    ['b', '#'],
    ['c', 'https://a.example/'],
  ]);
  for (const link of links) link.fire('click', { ctrlKey: false });
  expect([it.told.gone, it.told.links]).toEqual([
    [['/srv/a/data.csv', undefined]],
    ['https://a.example/'],
  ]);
});

test('HTML never becomes elements: a table is read, the rest is named or said in words', async () => {
  using _ = pageHere();
  const frame = `<table><thead><tr><th></th><th>name</th><th>price</th></tr></thead><tbody>
    <tr><th>0</th><td onclick="run()">a<script>run()</script></td><td>4.50</td></tr></tbody></table>
    <p>1 rows × 2 columns</p>`;
  const it = await under(
    gave({ 'text/html': frame, 'text/plain': 'as words' }),
    gave({ 'text/html': '<b>a</b><script>run()</script>', 'text/plain': 'a' }),
    gave({ 'text/html': '<b>a</b>', 'text/plain': '<IPython.core.display.HTML object>' }),
    gave({ 'application/javascript': 'run()' }),
    gave({ 'application/vnd.plotly.v1+json': { a: 1 } }),
    gave({ 'text/plain': '<a.B object at 0x7f00>' }),
    gave({}),
  );
  const [table] = it.came.all('table');
  expect(table?.all('th').map(({ textContent, scope }) => [textContent, scope])).toEqual([
    ['', 'col'],
    ['name', 'col'],
    ['price', 'col'],
    ['0', 'row'],
  ]);
  const aligned = [...(table?.all('th') ?? []), ...(table?.all('td') ?? [])];
  expect(aligned.map(({ dataset }) => dataset.align)).toEqual([
    'start',
    'start',
    'end',
    'start',
    'start',
    'end',
  ]);
  expect(table?.all('td').map(({ textContent }) => textContent)).toEqual(['a', '4.50']);
  expect([it.page.all('script').length, it.page.all('b').length]).toEqual([0, 0]);
  expect(it.came.children.slice(1).map((child) => (child as El).textContent)).toEqual([
    '1 rows × 2 columns',
    'a',
    'Not shown here: an output of the kind HTML.',
    'Not shown here: an output of the kind JavaScript.',
    'Not shown here: an output of the kind application/vnd.plotly.v1+json.',
    '<a.B object at 0x7f00>',
  ]);
});

test('a long table is folded as well', async () => {
  using _ = pageHere();
  const rows = Array.from({ length: 45 }, (_, at) => `<tr><td>${at}</td></tr>`);
  const it = await under(gave({ 'text/html': `<table>${rows.join('')}</table>` }));
  const hidden = () => it.came.all('tr').filter((row) => row.hidden === true).length;
  const [more] = it.came.all('button');
  expect([hidden(), more?.textContent]).toEqual([5, 'Show all 45 lines']);
  more?.fire('click');
  expect([hidden(), it.came.all('button').length]).toEqual([0, 0]);
});

test('Markdown, JSON and formulas that a cell gave', async () => {
  using _ = pageHere();
  const deep = JSON.parse(`${'['.repeat(60)}${']'.repeat(60)}`);
  const it = await under(
    gave({ 'text/markdown': ['**a** ', '[b](javascript:x)'], 'text/plain': 'no' }),
    gave({ 'application/json': { a: [1, null] }, 'text/plain': '<JSON object>' }),
    gave({ 'application/json': '{"a": 1}' }),
    gave({ 'application/json': deep, 'text/plain': 'too deep' }),
    gave({ 'application/json': Array.from({ length: 20_001 }, () => 0) }),
    gave({ 'text/latex': '$x^2$', 'text/plain': 'x**2' }),
    gave({ 'text/latex': '$x^2$', 'text/plain': '<IPython.core.display.Math object>' }),
  );
  expect(it.came.all('strong').map(({ textContent }) => textContent)).toEqual(['a']);
  expect(it.came.all('a')).toEqual([]);
  expect(it.came.children.slice(1).map((child) => (child as El).textContent)).toEqual([
    '{\n  "a": [\n    1,\n    null\n  ]\n}',
    '{"a": 1}',
    'too deep',
    'Not shown here: an output of the kind application/json.',
    'x**2',
    '$x^2$',
  ]);
});

test('after as much as a page can hold the rest is said to be missing', async () => {
  using now = pageHere();
  const rest = 'The rest is not shown here, there is too much of it. You can download the file.';
  const last = (it: { readonly page: El }) => (it.page.children.at(-1) as El).textContent;
  const many = await drawn(bookOf(Array.from({ length: 12_000 }, () => code('a'))));
  expect(many.page.children.length).toBeGreaterThan(5_000);
  expect(many.page.children.length).toBeLessThan(10_000);
  expect(last(many)).toBe(rest);
  // Within one cell.
  const one = await under(...Array.from({ length: 12_000 }, () => gave({ 'text/plain': 'a' })));
  expect(one.came.children.length).toBeLessThan(10_000);
  expect(last(one)).toBe(rest);
  // By the elements that are made of its text, and none of them is a cell's own.
  now.onMade = (el) => {
    Object.assign(el, { querySelectorAll: () => ({ length: 30_000 }) });
  };
  const cells = Array.from({ length: 4 }, () => code('a'));
  expect(last(await drawn(bookOf(cells)))).toBe('[1]aCopy');
  const heavy = await drawn(bookOf([...cells, words('b')]));
  expect([heavy.page.children.length, last(heavy)]).toEqual([5, rest]);
});

test('a cell that is as long as a file is shown as it is, and folded', async () => {
  using _ = pageHere();
  const it = await drawn(bookOf([code('f(\n'.repeat(30_000)), words('*a*\n'.repeat(20_000))]));
  expect([it.page.all('span').length, it.page.all('em').length]).toEqual([1, 0]);
  expect(it.texts('button')).toEqual(['Show all 30,000 lines', 'Show all 20,000 lines']);
});

test('a window that was closed meanwhile gets no pictures', async () => {
  using now = pageHere();
  const it = await under(gave({ 'image/png': PNG }));
  now.sight(it.came.all('img'), true);
  it.close();
  it.shown.dispose();
  await Bun.sleep(5);
  expect(now.urls.size).toBe(0);
});

const FULL = {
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
const WRONG: readonly unknown[] = [
  ...[null, true, 0, -1, 1.5, 1e300, '', 'a', '__proto__', '%', '\ud800', '\r\u001b[', '$'],
  ...[[], {}, [[]], [null], [{}], ['a', 1], { a: 1 }, { length: 5 }, { 'image/png': {} }],
];
/** The same with another value at one place, for each place and each value. */
function* spoiled(value: unknown): Generator<unknown> {
  yield* WRONG;
  if (typeof value !== 'object' || value === null) return;
  for (const [name, own] of Object.entries(value)) {
    for (const other of spoiled(own)) {
      if (Array.isArray(value)) yield value.with(Number(name), other);
      else yield { ...value, [name]: other };
    }
    // And with it missing.
    if (Array.isArray(value)) yield value.toSpliced(Number(name), 1);
    else yield Object.fromEntries(Object.entries(value).filter(([key]) => key !== name));
  }
}

test('one wrong value anywhere is never more than a notebook that is not shown', async () => {
  using now = pageHere();
  let shown = 0;
  let refused = 0;
  for (const book of spoiled(FULL)) {
    const text = JSON.stringify(book);
    const at = aStage('/a/b.ipynb', { '/a/b.ipynb': text });
    try {
      const { dispose } = await notebook(at.stage, at.hooks);
      now.sight((at.el.children[0] as El).all('img'), true);
      shown += 1;
      dispose();
    } catch (error) {
      const is = (error as { readonly code?: unknown }).code;
      if (is !== 'X_LOL_NOT_SHOWN') expect.unreachable(`${text.slice(0, 400)}: ${error}`);
      refused += 1;
    }
    expect(at.told.failures).toEqual([]);
  }
  // Nearly every one of them is a notebook still.
  expect([shown > 1_000, refused < 60]).toEqual([true, true]);
});
