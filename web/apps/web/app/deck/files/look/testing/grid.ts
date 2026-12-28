// A table that is made up, drawn as the only one of its file, and what a person does with it.
import { type Cell, drawBook, type Table } from '../grid/book';
import { aStage } from './file';
import type { El } from './page';

/** Of a row that nothing on this page has measured. */
export const TALL = 28;

/** Its rows say their number; `asked` are the parts that were read. */
export const tableOf = (
  size: number,
  more: Partial<Table> = {},
): Table & { readonly asked: string[] } => {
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

/** The grid of one table, and hands on it. */
export const opened = async (table: Table) => {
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

/** Keeps what is copied, or refuses it. */
export const clipboardOf = () => {
  const written: string[] = [];
  const clipboard = {
    isRefused: false,
    writeText: async (text: string): Promise<void> => {
      if (clipboard.isRefused) return Promise.reject(new RangeError('not allowed'));
      written.push(text);
    },
  };
  return { clipboard, written };
};

/** What is marked on the page, as text. As in a browser it is gone when its text is. */
export const selectionOf = () => {
  let marked: { readonly el: El; readonly children: El['children'] } | undefined;
  const now = (): El | undefined =>
    marked?.children === marked?.el.children ? marked?.el : undefined;
  const selection = {
    get isCollapsed(): boolean {
      return now() === undefined;
    },
    containsNode: (el: El): boolean => el === now(),
    selectAllChildren: (el: El): void => {
      marked = { el, children: el.children };
    },
  };
  Object.assign(document, { getSelection: () => selection });
  return (): string => now()?.textContent ?? '';
};
