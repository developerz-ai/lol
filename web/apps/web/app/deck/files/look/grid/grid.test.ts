import { expect, test } from '@ultimat3/testing';
import { aStage } from '../testing/file';
import { aPage, type El } from '../testing/page';
import { type Cell, drawBook, type Table } from './book';

/** Of a row that nothing on this page has measured. */
const TALL = 28;
/** The window of the tests is 400 × 300, and the head has the height of a row. */
const VIEW = 300 - TALL;

const tableOf = (size: number, more: Partial<Table> = {}): Table & { readonly asked: string[] } => {
  const asked: string[] = [];
  return {
    asked,
    columns: ['id', 'name'],
    size,
    more: false,
    rows: async (from, to) => {
      asked.push(`${from}-${to}`);
      return Array.from({ length: to - from }, (_, at): readonly Cell[] => [
        { text: String(from + at), is: 'number' },
        { text: `name ${from + at}` },
      ]);
    },
    ...more,
  };
};

const opened = async (table: Table) => {
  const stage = aStage('/a.csv', {});
  const shown = await drawBook(stage.stage, stage.hooks, [{ name: 'a', open: async () => table }]);
  const scroller = shown.scroller as unknown as El;
  const [grid] = stage.el.all('table') as readonly [El];
  const [body] = grid.all('tbody') as readonly [El];
  const lines = (): readonly El[] =>
    body.all('tr').filter((row) => row.attributes['aria-hidden'] !== 'true');
  const cellsOf = (row: El): readonly El[] =>
    row.all('td').filter((cell) => cell.dataset.gap !== 'true');
  const cell = (row: number, column: number): El | undefined => {
    const line = lines().find((one) => one.attributes['aria-rowindex'] === String(row + 2));
    return (
      line && cellsOf(line).find((one) => one.attributes['aria-colindex'] === String(column + 2))
    );
  };
  const [head] = grid.all('thead') as readonly [El];
  return {
    ...stage,
    shown,
    scroller,
    grid,
    lines,
    cell,
    cellsOf,
    heads: () => head.all('th').map((one) => one.textContent),
    /** The empty rows above and below. */
    gaps: () => {
      const all = body.all('tr');
      return [all.at(0), all.at(-1)].map((row) => Number.parseFloat(row?.style.height ?? ''));
    },
    numbers: () => lines().map((row) => Number(row.all('th')[0]?.textContent)),
    scroll: async (top: number, left = scroller.scrollLeft) => {
      scroller.scrollTop = top;
      scroller.scrollLeft = left;
      scroller.fire('scroll');
      await Bun.sleep(1);
    },
    press: (row: number, column: number) => grid.fire('click', { target: cell(row, column) }),
    key: (key: string, more = {}) => grid.fire('keydown', { key, code: '', ...more }),
    chosen: () => grid.all('td').filter((one) => one.attributes['aria-selected'] === 'true'),
    strip: () => stage.el.all('section')[0],
    /** Of the strip under the rows. */
    parts: (tag: string) => stage.el.all('section')[0]?.all(tag) ?? [],
  };
};

const clipboardOf = () => {
  const written: string[] = [];
  const clipboard = {
    isRefused: false,
    writeText: async (text: string): Promise<void> => {
      if (clipboard.isRefused) throw new RangeError('not allowed');
      written.push(text);
    },
  };
  return { clipboard, written };
};

test('of a million rows those near the view are on the page, wherever one is', async () => {
  using _ = aPage();
  const table = tableOf(1_000_000);
  const it = await opened(table);
  expect(it.told.facts).toBe('1,000,000 rows × 2 columns');
  expect(it.heads()).toEqual(['0'.repeat(100), 'id', 'name']);
  expect(it.lines()).toHaveLength(30);
  expect(it.cell(0, 1)?.textContent).toBe('name 0');
  expect(table.asked).toEqual(['0-100']);
  // A few steps draw nothing anew, more of them the rows that are missing.
  const first = it.cell(5, 0);
  await it.scroll(TALL * 5);
  expect(it.numbers().at(-1)).toBe(30);
  await it.scroll(TALL * 15);
  expect(it.numbers().at(-1)).toBe(45);
  expect(it.cell(5, 0)).toBe(first as El);
  expect(table.asked).toEqual(['0-100']);

  // Half of the bar is half of the rows.
  await it.scroll((8_000_000 - VIEW) / 2);
  const numbers = it.numbers();
  expect(numbers.length).toBeLessThan(60);
  expect(numbers[0]).toBeLessThan(500_000);
  expect(numbers.at(-1)).toBeGreaterThan(500_000);
  expect(table.asked.slice(1).toSorted()).toEqual(['499900-500000', '500000-500100']);
  const [above = 0, below = 0] = it.gaps();
  expect(Math.round(above + below) + numbers.length * TALL).toBe(8_000_000);
  // What is drawn lies around where the box is scrolled to.
  expect(above).toBeLessThan(it.scroller.scrollTop);
  expect(above + numbers.length * TALL).toBeGreaterThan(it.scroller.scrollTop + VIEW);

  await it.scroll(8_000_000 - VIEW);
  expect(it.numbers().at(-1)).toBe(1_000_000);
  expect(it.gaps()[1]).toBe(0);
  expect(it.cell(999_999, 1)?.textContent).toBe('name 999999');
  // Whoever drags the bar through all of them asks for no page that flew by.
  const before = table.asked.length;
  for (let at = 0; at < 200; at += 1) {
    it.scroller.scrollTop = at * 40_000;
    it.scroller.fire('scroll');
  }
  await Bun.sleep(5);
  expect(table.asked.length - before).toBeLessThan(5);
  it.shown.dispose();
});

test('after some steps the bar is put where the rows are, and they stay', async () => {
  using _ = aPage();
  const it = await opened(tableOf(1_000_000));
  await it.scroll(4_000_000);
  const place = (): number => {
    const [above = 0] = it.gaps();
    return Math.round(above - it.scroller.scrollTop - ((it.numbers()[0] ?? 0) - 1) * TALL);
  };
  for (let step = 1; step <= 5; step += 1) await it.scroll(4_000_000 + step * 200);
  const before = place();
  await Bun.sleep(200);
  expect(it.scroller.scrollTop).toBeLessThan(4_000_500);
  // The rows moved in the box by as much as the box was scrolled back.
  expect(Math.abs(place() - before)).toBeLessThanOrEqual(1);
  it.shown.dispose();
});

test('who scrolls up step by step does not come to the top of the box before that of the rows', async () => {
  using _ = aPage();
  const it = await opened(tableOf(100_000_000));
  await it.scroll(120_000);
  const [first = 0] = it.numbers();
  expect(first).toBeGreaterThan(200_000);
  for (let place = 110_000; place > 0; place -= 10_000) await it.scroll(place);
  await it.scroll(1000);
  // A hundred thousand pixels are some four thousand rows, and the bar is far from the top again.
  expect(first - (it.numbers()[0] ?? 0)).toBeLessThan(4300);
  expect(it.scroller.scrollTop).toBeGreaterThan(100_000);
  it.shown.dispose();
});

test('each row and cell says where it stands, for who cannot see it', async () => {
  using _ = aPage();
  const it = await opened(tableOf(5000, { note: 'Its newest rows could not be read.' }));
  const { attributes, tabIndex } = it.grid;
  expect(attributes).toMatchObject({
    role: 'grid',
    'aria-label': 'a',
    'aria-rowcount': '5001',
    'aria-colcount': '3',
  });
  expect(tabIndex).toBe(0);
  const remark = it.el.all('p').find(({ id }) => id === attributes['aria-describedby']);
  expect(remark?.textContent).toBe('Its newest rows could not be read.');
  await it.scroll(TALL * 1000);
  const [line] = it.lines();
  const at = it.numbers()[0] ?? 0;
  expect(line?.attributes['aria-rowindex']).toBe(String(at + 1));
  expect(line?.all('th')[0]?.attributes).toMatchObject({ scope: 'row', 'aria-colindex': '1' });
  expect(line && it.cellsOf(line).map((one) => one.attributes['aria-colindex'])).toEqual([
    '2',
    '3',
  ]);
});

test('a cell is one line of text and says what kind it is; a value that is not there has a word', async () => {
  using _ = aPage();
  const long = `<img src=x onerror=alert(1)> ${'x'.repeat(5000)}`;
  const cells: readonly Cell[] = [
    { text: '1', is: 'number' },
    { text: '', is: 'none' },
    { text: '' },
    { text: '12 bytes', is: 'bytes' },
    { text: long },
    { text: 'a\u202eb\u0007' },
  ];
  const columns = ['n', 'none', 'empty', 'bytes', 'long', 'odd', 'too few'];
  const it = await opened(tableOf(1, { columns, rows: async () => [cells] }));
  const [line] = it.lines() as readonly [El];
  const drawn = it.cellsOf(line);
  expect(drawn.map((one) => one.dataset.is)).toEqual([
    'number',
    'none',
    undefined,
    'bytes',
    undefined,
    undefined,
    undefined,
  ]);
  expect(drawn.map((one) => one.textContent.slice(0, 12))).toEqual([
    '1',
    'NULL',
    '',
    '12 bytes',
    '<img src=x o',
    'ab',
    '',
  ]);
  // More than any column shows, and not all of it.
  expect(drawn[4]?.textContent).toHaveLength(301);
  expect(drawn[4]?.textContent).toEndWith('…');
  expect(it.grid.all('img')).toEqual([]);
  // A name stands where its numbers do.
  expect(
    it.grid
      .all('thead')[0]
      ?.all('th')
      .map((one) => one.dataset.is)
      .slice(1, 3),
  ).toEqual(['number', undefined]);
});

test('a value that is missing stands at the end of a column of numbers, else at the start', async () => {
  using _ = aPage();
  const none: Cell = { text: 'NULL', is: 'none' };
  const rows: readonly (readonly Cell[])[] = [
    [{ text: '1', is: 'number' }, { text: 'a' }],
    [none, none],
  ];
  const it = await opened(tableOf(2, { columns: ['n', 'word'], rows: async () => rows }));
  const second = it.lines()[1] as El;
  expect(it.cellsOf(second).map((one) => one.dataset.end)).toEqual(['', undefined]);
});

test('of many columns those near the view are drawn, at the width the first rows gave them', async () => {
  using _ = aPage();
  const columns = Array.from({ length: 20_000 }, (_, at) => `c${String(at).padStart(5, '0')}`);
  const asked: string[] = [];
  const it = await opened(
    tableOf(200, {
      columns,
      rows: async (from, to) => {
        asked.push(`${from}-${to}`);
        // Later rows are wider than the first ones.
        return Array.from({ length: to - from }, (_, at) =>
          columns.map((_, column) => ({
            text: from + at < 10 ? 'ab' : `${from + at}:${column}`.repeat(9),
          })),
        );
      },
    }),
  );
  expect(it.told.facts).toBe('200 rows × the first 16,384 of 20,000 columns');
  expect(it.grid.attributes['aria-colcount']).toBe('16385');
  // Wide rows come in small pages.
  expect(asked[0]).toBe('0-10');
  const widths = (): readonly (string | undefined)[] =>
    it.grid.all('col').map(({ style }) => style.width);
  const [numbers, before, ...others] = widths();
  expect([numbers, before, others[0], others.at(-1)]).toEqual(['45px', '0px', '73px', undefined]);
  expect(others.length).toBeLessThan(15);
  await it.scroll(0, 73 * 5000);
  expect(it.heads().slice(1)).toContain('c05000');
  expect(it.cell(3, 5000)?.textContent).toBe('ab');
  expect([it.heads().length < 16, widths().at(1)]).toEqual([true, `${73 * 4997}px`]);
  expect(new Set(widths().slice(2, -1))).toEqual(new Set(['73px']));
  await it.scroll(0, 1e9);
  expect(it.heads().at(-1)).toBe('c16383');
  // Rows further down do not make it wider.
  const { width } = it.grid.style;
  await it.scroll(TALL * 100);
  expect([it.grid.style.width, widths().at(2)]).toEqual([width, '73px']);
});

test('a press on a cell shows all of its text under the rows, and what is too long in part', async () => {
  const { clipboard, written } = clipboardOf();
  using _ = aPage({ navigator: { clipboard } });
  const texts = ['two\nlines', 'y'.repeat(25_000), `${'z'.repeat(9_999)}😀 and more`];
  const rows = async () =>
    texts.map((text): readonly Cell[] => [{ text: '', is: 'none' }, { text }]);
  const it = await opened(tableOf(3, { rows }));
  expect(it.strip()).toBeUndefined();
  // Between the cells there is nothing to choose.
  it.grid.fire('click', { target: it.grid });
  expect(it.strip()).toBeUndefined();

  it.press(0, 1);
  const text = (): string | undefined => it.parts('pre')[0]?.textContent;
  const [copy, close] = it.parts('button') as readonly [El, El];
  expect([it.strip()?.attributes['aria-label'], text()]).toEqual(['name, row 1', 'two\nlines']);
  expect(it.chosen()).toEqual([it.cell(0, 1) as El]);
  expect(it.grid.attributes['aria-activedescendant']).toBe(it.cell(0, 1)?.attributes.id as string);
  expect(document.activeElement).toBe(it.grid as never);
  copy.fire('click');
  await Bun.sleep(1);
  expect([written, copy.textContent]).toEqual([['two\nlines'], 'Copied']);

  it.press(1, 1);
  expect([text()?.length, copy.textContent]).toEqual([10_000, 'Copy']);
  expect(it.parts('p')[0]?.textContent).toBe(
    'The first 10,000 of 25,000 letters are shown. “Copy” takes all of them.',
  );
  copy.fire('click');
  await Bun.sleep(1);
  expect(written.at(-1)).toHaveLength(25_000);
  // No half of a letter.
  it.press(2, 1);
  expect(text()).toBe('z'.repeat(9_999));
  it.press(0, 0);
  expect([text(), it.parts('pre')[0]?.dataset.is, it.parts('p')[0]?.textContent]).toEqual([
    'NULL',
    'none',
    '',
  ]);

  close.fire('click');
  expect([it.strip(), it.chosen(), it.grid.attributes['aria-activedescendant']]).toEqual([
    undefined,
    [],
    undefined,
  ]);
});

test('where copying is not allowed the text is marked, and the next cell is copied as before', async () => {
  const { clipboard, written } = clipboardOf();
  const { setTimeout: wait } = globalThis;
  // The button says for two seconds what became of it, which are twenty milliseconds here.
  const soon = (run: () => void, ms: number) => wait(run, ms / 100);
  using _ = aPage({ navigator: { clipboard }, setTimeout: soon });
  const marked: unknown[] = [];
  const it = await opened(tableOf(3));
  Object.assign(document, {
    getSelection: () => ({ selectAllChildren: (el: unknown) => marked.push(el) }),
  });
  // Nothing is chosen yet: the key is the browser's.
  expect(it.key('c', { ctrlKey: true })).toBe(false);
  it.press(1, 1);
  const [copy] = it.parts('button') as readonly [El];
  clipboard.isRefused = true;
  expect(it.key('c', { ctrlKey: true })).toBe(true);
  await Bun.sleep(1);
  expect([copy.textContent, marked]).toEqual([
    'Not allowed: marked instead',
    it.parts('pre') as El[],
  ]);
  await Bun.sleep(40);
  expect(copy.textContent).toBe('Copy');
  clipboard.isRefused = false;
  it.key('c', { metaKey: true });
  // Somebody goes on before the browser has answered: the button speaks of the other cell now.
  it.press(2, 1);
  await Bun.sleep(1);
  expect([written, copy.textContent]).toEqual([['name 1'], 'Copy']);
});

test('the arrows move the chosen cell and bring it into sight', async () => {
  using _ = aPage();
  const columns = Array.from({ length: 30 }, (_, at) => `c${at}`);
  const rows = async (from: number, to: number) =>
    Array.from({ length: to - from }, (_, at) =>
      columns.map((name) => ({ text: `${name}:${from + at}` })),
    );
  const it = await opened(tableOf(100_000, { columns, rows }));
  const at = (): string | undefined => it.chosen()[0]?.textContent;
  await it.scroll(TALL * 50 + 5, 65);
  // Through the frame, which has the keys at first: the first cell of which all is in sight.
  it.shown.move?.(0, 1);
  expect(at()).toBe('c2:51');
  expect(document.activeElement).toBe(it.grid as never);
  it.shown.move?.(1, 1);
  expect(at()).toBe('c3:52');
  // And then the table itself, which the frame does not hear of.
  expect(it.key('ArrowUp')).toBe(true);
  for (let step = 0; step < 5; step += 1) it.key('ArrowUp');
  expect(at()).toBe('c3:46');
  expect(it.scroller.scrollTop).toBe(46 * TALL);
  for (let step = 0; step < 12; step += 1) it.key('ArrowDown');
  expect(it.scroller.scrollTop).toBe(59 * TALL - VIEW);
  it.key('End');
  expect(at()).toBe('c29:58');
  const left = it.scroller.scrollLeft;
  expect(left).toBeGreaterThan(500);
  it.key('ArrowRight');
  expect([at(), it.scroller.scrollLeft]).toEqual(['c29:58', left]);
  it.key('Home');
  expect([at(), it.scroller.scrollLeft]).toEqual(['c0:58', 0]);
  it.key('PageDown');
  expect(at()).toBe('c0:67');
  expect(it.key('Tab')).toBe(false);
  const stops: string[] = [];
  it.key('Home', { stopPropagation: () => stops.push('Home') });
  expect(stops).toEqual(['Home']);
  // It is not lost when it is scrolled out of sight, and found again.
  await it.scroll(TALL * 5000);
  expect([it.chosen(), it.grid.attributes['aria-activedescendant']]).toEqual([[], undefined]);
  it.key('ArrowDown');
  await Bun.sleep(1);
  expect(at()).toBe('c0:68');
});

test('a chosen cell whose row is still on its way says so, and is filled in', async () => {
  const { clipboard, written } = clipboardOf();
  using _ = aPage({ navigator: { clipboard } });
  const waiting: (() => void)[] = [];
  const table = tableOf(5000);
  const rows = async (from: number, to: number) => {
    if (from > 0) await new Promise<void>((come) => waiting.push(come));
    return table.rows(from, to);
  };
  const it = await opened({ ...table, rows });
  it.press(0, 1);
  it.key('End', { ctrlKey: true });
  const text = (): string | undefined => it.parts('pre')[0]?.textContent;
  expect([
    text(),
    it.cell(4999, 1)?.textContent,
    it.lines().at(-1)?.attributes['aria-busy'],
  ]).toEqual(['Loading', '…', 'true']);
  // There is nothing to copy yet.
  it.key('c', { ctrlKey: true });
  // Also when somebody looks elsewhere meanwhile.
  await it.scroll(0);
  while (waiting.length > 0) {
    waiting.shift()?.();
    await Bun.sleep(1);
  }
  expect([text(), written]).toEqual(['name 4999', []]);
  await it.scroll(5000 * TALL);
  expect([it.cell(4999, 1)?.textContent, it.lines().at(-1)?.attributes['aria-busy']]).toEqual([
    'name 4999',
    undefined,
  ]);
});

test('in the text of a cell the arrows scroll, and no other cell is chosen', async () => {
  using _ = aPage();
  const it = await opened(tableOf(3));
  it.press(1, 1);
  const [text] = it.parts('pre') as readonly [El];
  const isKept = (key: string): boolean => {
    const event = new Event('keydown', { bubbles: true });
    let isStopped = false;
    Object.assign(event, {
      key,
      stopPropagation: () => {
        isStopped = true;
      },
    });
    text.dispatchEvent(event);
    return isStopped;
  };
  expect(['ArrowDown', 'Home', 'PageUp', 'Escape', 'c'].map(isKept)).toEqual([
    true,
    true,
    true,
    false,
    false,
  ]);
});

test('a window of another size or with larger letters has the same rows in sight', async () => {
  using page = aPage();
  const it = await opened(tableOf(100_000));
  await it.scroll(TALL * 700);
  expect(it.lines()).toHaveLength(50);
  it.scroller.clientHeight = 900;
  page.resized();
  expect([it.lines().length, it.scroller.scrollTop]).toEqual([72, TALL * 700]);
  const [head] = it.grid.all('tr') as readonly [El];
  const [ruler] = it.grid.all('span') as readonly [El];
  const { width } = it.grid.style;
  [head.offsetHeight, ruler.offsetWidth] = [56, 1500];
  page.resized();
  expect(it.scroller.scrollTop).toBe(56 * 700);
  expect(it.grid.style.getPropertyValue('--tall')).toBe('56px');
  expect(Number.parseFloat(it.grid.style.width ?? '')).toBeGreaterThan(
    1.9 * Number.parseFloat(width ?? ''),
  );
});

test('after it was closed nothing goes on', async () => {
  using page = aPage();
  const table = tableOf(1_000_000);
  const it = await opened(table);
  it.press(0, 1);
  it.scroller.scrollTop = 4_000_000;
  it.scroller.fire('scroll');
  const asked = table.asked.length;
  it.shown.dispose();
  expect([page.watching(), it.el.all('table'), it.el.all('section')]).toEqual([0, [], []]);
  it.scroller.scrollTop = 100;
  it.scroller.fire('scroll');
  expect(it.key('ArrowDown')).toBe(false);
  it.shown.move?.(0, 1);
  await Bun.sleep(200);
  expect([table.asked.length, it.scroller.scrollTop, it.told.failures]).toEqual([asked, 100, []]);
});
