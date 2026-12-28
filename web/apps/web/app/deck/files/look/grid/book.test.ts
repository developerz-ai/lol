import { expect, test } from '@ultimat3/testing';
import { because, refused, toldIn } from '../errors';
import { aStage } from '../testing/file';
import { aPage, type El } from '../testing/page';
import { type Book, drawBook, type Leaf, type Table } from './book';

const tableOf = (name: string, more: Partial<Table> = {}): Table => ({
  columns: [name],
  size: 3,
  more: false,
  rows: async (from, to) =>
    Array.from({ length: to - from }, (_, at) => [{ text: `${name} ${from + at}` }]),
  ...more,
});
const leaf = (name: string, more: Partial<Table> = {}): Leaf => ({
  name,
  open: async () => tableOf(name, more),
});

/** One that opens when the test says so. */
const slow = (name: string, more: Partial<Table> = {}) => {
  const waiting: { readonly come: () => void; readonly fail: (error: unknown) => void }[] = [];
  const open = () =>
    new Promise<Table>((resolve, reject) =>
      waiting.push({ come: () => resolve(tableOf(name, more)), fail: reject }),
    );
  return { leaf: { name, open }, waiting };
};

const drawn = async (book: Book, first?: number, open?: string) => {
  const stage = aStage('/a.db', {});
  const shown = await drawBook(stage.stage, { ...stage.hooks, open }, book, first);
  await Bun.sleep(1);
  const { el } = stage;
  const tabs = (): readonly El[] =>
    el.all('button').filter(({ attributes }) => attributes.role === 'tab');
  const said = (role: string): readonly string[] =>
    el
      .all('p')
      .filter(({ attributes }) => attributes.role === role)
      .map((one) => one.textContent);
  return {
    ...stage,
    shown,
    tabs,
    choose: async (at: number): Promise<void> => {
      tabs()[at]?.fire('click');
      await Bun.sleep(1);
    },
    open: () =>
      tabs()
        .filter(({ attributes }) => attributes['aria-selected'] === 'true')
        .map((one) => one.textContent),
    cells: () =>
      el
        .all('td')
        .map((one) => one.textContent)
        .filter(Boolean),
    /** What the open leaf has to say. */
    remark: () => said('status')[0],
    waiting: () => said('status')[1],
    trouble: () => said('alert')[0],
  };
};

test('of one leaf only its rows are drawn, and what is wrong with it is said by the frame', async () => {
  using _ = aPage();
  const it = await drawn([leaf('one')]);
  expect([it.tabs(), it.cells(), it.told.facts]).toEqual([
    [],
    ['one 0', 'one 1', 'one 2'],
    '3 rows × 1 column',
  ]);
  expect(it.shown.scroller).toBe(it.el.all('table')[0]?.parent as never);
  const reasonOf = async (one: Leaf) =>
    toldIn(await drawn([one]).catch((error: unknown) => error)).reason;
  expect(
    await reasonOf({
      name: 'a',
      open: async () => {
        throw because('tooLong');
      },
    }),
  ).toBe('tooLong');
  expect(
    await reasonOf(
      leaf('a', {
        rows: async () => {
          throw because('locked');
        },
      }),
    ),
  ).toBe('locked');
  // Rows that are asked for later: the frame takes all of it away.
  const rows = async (from: number, to: number) => {
    if (from > 0) throw because('changed');
    return Array.from({ length: to }, () => []);
  };
  const late = await drawn([leaf('a', { size: 1000, rows })]);
  expect(late.told.failures).toEqual([]);
  const scroller = late.shown.scroller as unknown as El;
  scroller.scrollTop = 20_000;
  scroller.fire('scroll');
  await Bun.sleep(1);
  expect(late.told.failures.map((error) => toldIn(error).reason)).toEqual(['changed']);
});

test('a table that is longer than what can be asked for says so, and one with nothing in it', async () => {
  using _ = aPage();
  const columns = ['a', 'b'];
  expect((await drawn([leaf('a', { size: 250_000, more: true, columns })])).told.facts).toBe(
    'first 250,000 rows × 2 columns',
  );
  expect((await drawn([leaf('a', { size: 1, columns })])).told.facts).toBe('1 row × 2 columns');
  const none = await drawn([
    leaf('a', { size: 0, columns, rows: () => expect.unreachable('no rows') }),
  ]);
  expect([none.told.facts, none.cells(), none.el.all('th')]).toMatchObject([
    '0 rows × 2 columns',
    [],
    { length: 3 },
  ]);
  none.shown.move?.(0, 1);
  expect(none.el.all('section')).toEqual([]);
  for (const book of [
    [],
    [leaf('a', { columns: [], size: 0 })],
    [leaf('a', { columns: [], size: 0 }), leaf('b')],
  ]) {
    const it = await drawn(book);
    expect([it.el.textContent, it.told.facts]).toEqual([
      expect.stringContaining('It has nothing in it.'),
      '',
    ]);
    it.shown.move?.(0, 1);
    it.shown.dispose();
  }
});

test('more leaves have a row of tabs, one of which is open', async () => {
  using _ = aPage();
  const it = await drawn([leaf('one'), leaf('two\u202e'), leaf(' ')], 1);
  expect(it.tabs().map((one) => one.textContent)).toEqual(['one', 'two', '3']);
  expect([it.open(), it.cells()[0], it.told.facts]).toEqual([
    ['two'],
    'two\u202e 0'.replace('\u202e', ''),
    '3 rows × 1 column',
  ]);
  expect(it.tabs().map(({ tabIndex }) => tabIndex)).toEqual([-1, 0, -1]);
  const [one, two] = it.tabs() as readonly [El, El];
  const panel = it.el.all('div').find(({ attributes }) => attributes.role === 'tabpanel');
  expect([two.attributes['aria-controls'], panel?.attributes['aria-labelledby']]).toEqual([
    panel?.id,
    two.id,
  ] as never);
  expect(two.scrolledTo).toBe(true);
  await it.choose(0);
  expect([it.open(), it.cells()[0], one.tabIndex, two.tabIndex]).toEqual([['one'], 'one 0', 0, -1]);
  // One that is not there is the last one.
  expect((await drawn([leaf('one'), leaf('two')], 7)).open()).toEqual(['two']);
});

test('the arrows walk the tabs, around both ends', async () => {
  using _ = aPage();
  const it = await drawn([leaf('one'), leaf('two'), leaf('three')]);
  const press = async (key: string, more = {}): Promise<boolean> => {
    const at = it.tabs().findIndex(({ tabIndex }) => tabIndex === 0);
    const isTaken = it.tabs()[at]?.fire('keydown', { key, ...more }) ?? false;
    await Bun.sleep(1);
    return isTaken;
  };
  const walked: (readonly string[])[] = [];
  for (const key of ['ArrowRight', 'End', 'ArrowRight', 'ArrowLeft', 'Home']) {
    expect(await press(key)).toBe(true);
    walked.push(it.open());
    expect(document.activeElement?.textContent).toBe(it.open()[0] ?? '');
  }
  expect(walked.flat()).toEqual(['two', 'three', 'one', 'three', 'one']);
  expect(it.cells()[0]).toBe('one 0');
  // The frame would move the chosen cell as well.
  const stops: string[] = [];
  await press('End', { stopPropagation: () => stops.push('End') });
  expect(stops).toEqual(['End']);
  expect([await press('a'), await press('ArrowRight', { altKey: true })]).toEqual([false, false]);
});

test('one leaf is read at a time, and after it only the one that was chosen last', async () => {
  using _ = aPage();
  let asked = 0;
  const rows = async () => {
    asked += 1;
    return [];
  };
  const [one, two, three] = [slow('one', { rows }), slow('two'), slow('three')];
  const read = (): readonly number[] => [one, two, three].map(({ waiting }) => waiting.length);
  const it = await drawn([one.leaf, two.leaf, three.leaf, leaf('four')]);
  // Its tab is the open one at once, and nothing else is begun: each can take all the memory there is.
  for (const [at, name] of [
    [1, 'two'],
    [2, 'three'],
    [1, 'two'],
    [2, 'three'],
  ] as const) {
    await it.choose(at);
    expect([it.open(), read()]).toEqual([[name], [1, 0, 0]]);
  }
  one.waiting[0]?.come();
  await Bun.sleep(1);
  // Nobody looks at it, so its rows are not read either.
  expect([read(), asked, it.cells()]).toEqual([[1, 0, 1], 0, []]);
  three.waiting[0]?.come();
  await Bun.sleep(1);
  expect([it.open(), it.cells()[0], it.el.all('table').length]).toEqual([['three'], 'three 0', 1]);
  // One that fails late does not speak for another one, nor keep it from being read.
  await it.choose(0);
  await it.choose(3);
  one.waiting[1]?.fail(because('broken'));
  await Bun.sleep(1);
  expect([it.cells()[0], it.trouble()]).toEqual(['four 0', undefined]);
  // Chosen again it is read again.
  await it.choose(2);
  expect([read(), it.cells(), it.told.facts]).toEqual([[2, 0, 2], [], '']);
});

test('rows that come after another leaf was chosen are not drawn', async () => {
  using _ = aPage();
  const come: (() => void)[] = [];
  const rows = () => new Promise<readonly []>((resolve) => come.push(() => resolve([])));
  const it = await drawn([leaf('one', { rows }), leaf('two')]);
  await it.choose(1);
  come[0]?.();
  await Bun.sleep(1);
  expect([it.cells()[0], it.el.all('table').length]).toEqual(['two 0', 1]);
});

test('a slow leaf says that it loads, after a while, and so does one that waits for it', async () => {
  using _ = aPage();
  const one = slow('one');
  const it = await drawn([one.leaf, leaf('two')]);
  await Bun.sleep(200);
  expect(it.waiting()).toBe('');
  await Bun.sleep(300);
  expect(it.waiting()).toBe('Loading');
  one.waiting[0]?.come();
  await Bun.sleep(1);
  expect([it.waiting(), it.cells()[0]]).toEqual(['', 'one 0']);
  await it.choose(1);
  await Bun.sleep(450);
  expect(it.waiting()).toBe('');
  await it.choose(0);
  await it.choose(1);
  await Bun.sleep(450);
  expect([it.waiting(), it.cells()]).toEqual(['Loading', []]);
  one.waiting[1]?.come();
  await Bun.sleep(1);
  expect([it.waiting(), it.cells()[0]]).toEqual(['', 'two 0']);
});

test('one that cannot be read says why in its place, and the others are shown as before', async () => {
  using _ = aPage();
  let isMended = false;
  const bad: Leaf = {
    name: 'bad',
    open: async () => {
      if (!isMended) throw because('tooLong');
      return tableOf('bad');
    },
  };
  const gone = { code: 'gone', message: 'The server is gone.', fix: 'Start it.' };
  const rows = async (from: number) => {
    if (from > 0) throw refused(gone);
    return [];
  };
  const odd = leaf('odd', {
    rows: async () => {
      throw new RangeError('odd');
    },
  });
  const it = await drawn([bad, leaf('two'), leaf('late', { size: 1000, rows }), odd]);
  expect(it.trouble()).toStartWith('There is too much in it');
  expect([it.told.failures, it.told.facts]).toEqual([[], '']);
  await it.choose(1);
  expect([it.trouble(), it.cells()[0]]).toEqual([undefined, 'two 0']);
  await it.choose(3);
  expect(it.trouble()).toStartWith('This file cannot be read.');
  await it.choose(2);
  expect(it.trouble()).toBeUndefined();
  const scroller = it.shown.scroller as unknown as El;
  scroller.scrollTop = 20_000;
  scroller.fire('scroll');
  await Bun.sleep(1);
  expect([it.trouble(), it.el.all('table'), scroller.scrollTop]).toEqual([
    'The server is gone. Start it.',
    [],
    0,
  ]);
  // What was wrong may be over.
  await it.choose(0);
  isMended = true;
  it.el.all('button').at(-1)?.fire('click');
  await Bun.sleep(1);
  expect([it.trouble(), it.cells()[0]]).toEqual([undefined, 'bad 0']);
});

test('when the file has changed all of it is read anew, once somebody asks for that', async () => {
  using _ = aPage();
  let opened = 0;
  const late: Leaf = {
    name: 'late',
    open: async () => {
      opened += 1;
      throw refused({ code: 'changed', message: 'It is another one.' });
    },
  };
  const it = await drawn([leaf('one'), late, leaf('two')]);
  await it.choose(1);
  expect([it.trouble(), it.told.anew]).toEqual(['It is another one.', []]);
  // What the others would show is of the file as it was, and so nothing is asked of them.
  await it.choose(2);
  expect([it.open(), it.trouble(), it.cells(), it.told.facts]).toEqual([
    ['two'],
    'It is another one.',
    [],
    '',
  ]);
  await it.choose(1);
  it.el.all('button').at(-1)?.fire('click');
  await Bun.sleep(1);
  expect([it.told.anew, opened]).toEqual([['late'], 1]);

  // So does one whose rows are of another file, and not one that is wrong in another way.
  const rows = async (from: number) => {
    if (from > 0) throw because('changed');
    return [];
  };
  const more = await drawn([leaf('long', { size: 1000, rows }), leaf('two')]);
  expect(more.told.facts).toBe('1,000 rows × 1 column');
  const scroller = more.shown.scroller as unknown as El;
  scroller.scrollTop = 20_000;
  scroller.fire('scroll');
  await Bun.sleep(1);
  expect(more.told.facts).toBe('');
  more.el.all('button').at(-1)?.fire('click');
  expect(more.told.anew).toEqual(['long']);
  // It is drawn anew with that leaf open, if it is still there.
  const names = [leaf('one'), leaf('two'), leaf('three')];
  expect((await drawn(names, 0, 'three')).open()).toEqual(['three']);
  expect((await drawn(names, 1, 'gone')).open()).toEqual(['two']);
});

test('what is taken away with the keys on it hands them to the tab, and not to the page', async () => {
  using _ = aPage();
  const rows = async (from: number) => {
    if (from > 0) throw because('broken');
    return [];
  };
  const it = await drawn([leaf('one', { size: 1000, rows }), leaf('two')]);
  const focused = (): string | undefined => document.activeElement?.textContent;
  it.shown.move?.(0, 1);
  expect(document.activeElement).toBe(it.el.all('table')[0] as never);
  it.el.all('table')[0]?.fire('keydown', { key: 'End', ctrlKey: true });
  await Bun.sleep(1);
  expect([it.trouble()?.slice(0, 9), focused()]).toEqual(['This file', 'one']);
  const again = it.el.all('button').at(-1);
  again?.focus();
  expect(focused()).toBe('Try again');
  again?.fire('click');
  expect(focused()).toBe('one');
  await Bun.sleep(1);
  // Keys that somebody has elsewhere stay there.
  document.body.focus();
  await it.choose(1);
  expect(document.activeElement).toBe(document.body);
});

test('what somebody must know of a leaf stands over its rows, and goes with it', async () => {
  using _ = aPage();
  const note = 'The newest <b>changes</b> could\u202e not be read.';
  const it = await drawn([leaf('one', { note }), leaf('two')]);
  const words = 'The newest <b>changes</b> could not be read.';
  expect([it.remark(), it.el.all('b')]).toEqual([words, []]);
  const place = it.el.all('p').find((one) => one.textContent === words);
  expect(it.el.all('table')[0]?.attributes['aria-describedby']).toBe(place?.id as string);
  // Over what scrolls, and not in it.
  const [above, scroller] = place?.parent?.children ?? [];
  expect([above, scroller]).toEqual([place, it.shown.scroller] as never);
  await it.choose(1);
  expect([it.remark(), it.el.all('table')[0]?.attributes['aria-describedby']]).toEqual([
    '',
    undefined,
  ]);
  await it.choose(0);
  expect(it.remark()).toBe(words);
});

test('of thousands of leaves the first have a tab, and the row says so', async () => {
  using _ = aPage();
  const it = await drawn(Array.from({ length: 2_500 }, (_, at) => leaf(`t${at}`)));
  expect(it.tabs()).toHaveLength(2_000);
  expect(it.el.all('p')[0]?.textContent).toBe('The first 2,000 of 2,500');
});

test('a window that is closed ends all of it', async () => {
  using page = aPage();
  const one = slow('one');
  const it = await drawn([one.leaf, leaf('two')]);
  it.close();
  it.shown.dispose();
  one.waiting[0]?.come();
  await Bun.sleep(450);
  expect([it.cells(), it.waiting(), it.trouble(), it.told.failures, page.watching()]).toEqual([
    [],
    '',
    undefined,
    [],
    0,
  ]);
  // While the only leaf is read.
  const two = slow('two');
  const stage = aStage('/a.csv', {});
  const drawing = drawBook(stage.stage, stage.hooks, [two.leaf]).catch((error: unknown) => error);
  stage.close();
  expect(await drawing).toBeInstanceOf(DOMException);
  two.waiting[0]?.come();
  await Bun.sleep(1);
  expect(stage.el.all('table')).toEqual([]);
});
