// The chosen cell under the rows, as it is reached: by a press on a cell, and the keys.
import { expect, test } from '@ultimat3/testing';
import { clipboardOf, opened, selectionOf, TALL, tableOf } from '../testing/grid';
import { aPage, type El } from '../testing/page';
import type { Cell } from './book';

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

test('a text of which only the beginning was read says so, also on the button', async () => {
  const { clipboard, written } = clipboardOf();
  const { setTimeout: wait } = globalThis;
  const soon = (run: () => void, ms: number) => wait(run, ms / 100);
  using _ = aPage({ navigator: { clipboard }, setTimeout: soon });
  const cells: readonly Cell[] = [
    { text: 'some', isCut: true },
    { text: 'y'.repeat(25_000), isCut: true },
    { text: 'all of it', isCut: false },
  ];
  const it = await opened(tableOf(1, { columns: ['a', 'b', 'c'], rows: async () => [cells] }));
  const [line] = it.lines() as readonly [El];
  expect(it.cellsOf(line).map((one) => one.textContent.slice(-2))).toEqual(['e…', 'y…', 'it']);
  const note = (): string | undefined => it.parts('p')[0]?.textContent;
  it.press(0, 0);
  const [copy] = it.parts('button') as readonly [El];
  expect([it.parts('pre')[0]?.textContent, note(), copy.textContent]).toEqual([
    'some',
    'This is only its beginning: the rest was not read.',
    'Copy the beginning',
  ]);
  copy.fire('click');
  await Bun.sleep(1);
  expect([written, copy.textContent]).toEqual([['some'], 'Copied']);
  await Bun.sleep(40);
  expect(copy.textContent).toBe('Copy the beginning');
  it.press(0, 1);
  expect(note()).toBe(
    'This is only its beginning, 25,000 letters, and the first 10,000 of them are shown. “Copy the beginning” takes all 25,000.',
  );
  it.press(0, 2);
  expect([note(), copy.textContent]).toEqual(['', 'Copy']);
});

test('where copying is not allowed the text is marked, and the next cell is copied as before', async () => {
  const { clipboard, written } = clipboardOf();
  const { setTimeout: wait } = globalThis;
  // The button says for two seconds what became of it, which are twenty milliseconds here.
  const soon = (run: () => void, ms: number) => wait(run, ms / 100);
  using _ = aPage({ navigator: { clipboard }, setTimeout: soon });
  const it = await opened(tableOf(3));
  const marked = selectionOf();
  // Nothing is chosen yet: the key is the browser's.
  expect(it.key('c', { ctrlKey: true })).toBe(false);
  it.press(1, 1);
  const [copy] = it.parts('button') as readonly [El];
  clipboard.isRefused = true;
  expect(it.key('c', { ctrlKey: true })).toBe(true);
  await Bun.sleep(1);
  expect([copy.textContent, marked()]).toEqual(['Not allowed: marked instead', 'name 1']);
  await Bun.sleep(40);
  expect(copy.textContent).toBe('Copy');
  // The browser copies what is marked, but only if the key gets to it.
  expect(it.key('c', { ctrlKey: true })).toBe(false);
  it.press(2, 1);
  it.press(1, 1);
  clipboard.isRefused = false;
  expect(it.key('c', { metaKey: true })).toBe(true);
  // Somebody goes on before the browser has answered: the button speaks of the other cell now.
  it.press(2, 1);
  await Bun.sleep(1);
  expect([written, copy.textContent]).toEqual([['name 1'], 'Copy']);
});

test('of a text that is not all there only what is there is marked, and that is said', async () => {
  const { clipboard } = clipboardOf();
  clipboard.isRefused = true;
  using _ = aPage({ navigator: { clipboard } });
  const cells: readonly Cell[] = [
    { text: 'y'.repeat(25_000) },
    { text: 'some', isCut: true },
    { text: 'y'.repeat(10_000) },
  ];
  const it = await opened(tableOf(1, { columns: ['a', 'b', 'c'], rows: async () => [cells] }));
  const marked = selectionOf();
  const said: unknown[] = [];
  for (const column of cells.keys()) {
    it.press(0, column);
    it.key('c', { ctrlKey: true });
    await Bun.sleep(1);
    said.push([it.parts('button')[0]?.textContent, marked().length]);
  }
  expect(said).toEqual([
    ['Not allowed: only the part shown is marked', 10_000],
    ['Not allowed: only the part shown is marked', 4],
    ['Not allowed: marked instead', 10_000],
  ]);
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
