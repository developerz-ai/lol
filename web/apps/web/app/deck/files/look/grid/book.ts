// Rows and columns, whoever has read them: a CSV file, a sheet of Excel, a table of a database. The
// readers know files and draw nothing; what is drawn here knows no file.

import { decimal } from '../../../parts/format';
import { asSeen } from '../../../parts/from-relay';
import { make } from '../dom';
import { codeIn, toldIn } from '../errors';
import type { Hooks, Shown, Stage } from '../viewer';
import { Grid, MOST_COLUMNS } from './grid';
import { leavesOf, MOST_LEAVES } from './leaves';
import { rowsPerPage } from './pages';
import { button } from './strip';
import { cut } from './text';

export interface Cell {
  readonly text: string;
  /** Stands at the end of its column, as numbers are read; `none` is a value that is not there. */
  readonly is?: 'number' | 'none' | 'bytes';
  /** `text` is only its beginning. */
  readonly isCut?: boolean;
}
export type Row = readonly Cell[];

export interface Table {
  /** What stands over each column. Every row has as many cells or fewer. */
  readonly columns: readonly string[];
  /** How many rows can be asked for. */
  readonly size: number;
  /** There are more in the file than can be asked for. */
  readonly more: boolean;
  /** What somebody must know who reads these rows: a sentence, in the reader's language. */
  readonly note?: string;
  /** Those from `from` to before `to`, both within `size`. What throws is said in place of the table. */
  rows(from: number, to: number): Promise<readonly Row[]>;
}

export interface Leaf {
  readonly name: string;
  /** Read when it is chosen, and again when it is chosen again. */
  open(): Promise<Table>;
}

/** Of one leaf no name is drawn. */
export type Book = readonly Leaf[];

/** A leaf that is there sooner says nothing of loading: a word that comes and goes is a flash. */
const QUIET_MS = 400;
const MOST_NOTE = 2_000;
const MOST_LABEL = 200;

/** Two windows can each have a grid. */
let made = 0;

const factsOf = ({ columns, size, more }: Table, t: Stage['t']): string => {
  const number = (value: number): string => decimal(t.locale, value, 0);
  const all = columns.length;
  const vars = {
    rows: t('look.grid.rows', { count: size, many: number(size) }),
    columns:
      all > MOST_COLUMNS
        ? t('look.grid.columnsCut', { shown: number(MOST_COLUMNS), all: number(all) })
        : t('look.grid.columns', { count: all, many: number(all) }),
  };
  return more ? t('look.grid.factsCut', vars) : t('look.grid.facts', vars);
};

/** `first`: the leaf that is open at the start, unless the hooks name another one. */
export const drawBook = async (
  stage: Stage,
  hooks: Hooks,
  book: Book,
  first = 0,
): Promise<Shown> => {
  const { signal, still, t } = stage;
  made += 1;
  const id = `look-grid-${made}`;
  const remark = make('p', 'remark');
  remark.id = `${id}-remark`;
  // There before it says something, or a screen reader does not read it out.
  remark.setAttribute('role', 'status');
  const scroller = make('div', 'grid');
  const waiting = make('p', 'waiting');
  waiting.setAttribute('role', 'status');
  const panel = make('div', 'leaf', [remark, scroller, waiting]);
  panel.id = `${id}-leaf`;

  let grid: Grid | undefined;
  /** Of the leaf that was chosen last; whatever comes for another one is late. */
  let turn = {};
  /** Ends with the leaf that is read now: nobody can stop it, and two at once can fill the memory. */
  let reading: Promise<unknown> = Promise.resolve();
  let word: ReturnType<typeof setTimeout> | undefined;
  const clear = (): void => {
    turn = {};
    clearTimeout(word);
    waiting.textContent = '';
    remark.textContent = '';
    grid?.dispose();
    grid = undefined;
    scroller.replaceChildren();
    scroller.scrollTop = 0;
    scroller.scrollLeft = 0;
  };
  const show = async (leaf: Leaf, failed: (error: unknown) => void): Promise<void> => {
    clear();
    const mine = turn;
    stage.facts('');
    await reading;
    if (turn !== mine) return;
    const opened = leaf.open();
    reading = opened.catch(() => undefined);
    const table = await still(opened);
    if (turn !== mine) return;
    const per = rowsPerPage(table.columns.length);
    const rows = table.size === 0 ? [] : await still(table.rows(0, Math.min(per, table.size)));
    if (turn !== mine) return;
    clearTimeout(word);
    waiting.textContent = '';
    if (table.note !== undefined) remark.textContent = asSeen(cut(table.note, MOST_NOTE));
    if (table.columns.length === 0) {
      scroller.append(make('p', 'nothing', [t('look.other.none')]));
      return;
    }
    const label = asSeen(cut(leaf.name, MOST_LABEL)) || t('look.type.data');
    grid = new Grid({ table, first: rows, per, label, id, remark, scroller, t, failed });
    stage.facts(factsOf(table, t));
  };

  const shown = {
    scroller,
    move: (x: number, y: number) => grid?.move(x, y),
    dispose: clear,
  };
  const [only, second] = book;
  if (only === undefined || second === undefined) {
    stage.el.append(panel);
    // What goes wrong with the only one is said by the frame, which can also show its text instead.
    if (only !== undefined) await show(only, stage.fail);
    else scroller.append(make('p', 'nothing', [t('look.other.none')]));
    return shown;
  }

  /** The file is another one by now. No leaf is of that one, also where it could still be shown. */
  let changed: { readonly error: unknown } | undefined;
  /** What has the keys is taken away with the leaf, and then the page would have them. */
  const holdKeys = (): void => {
    if (panel.contains(document.activeElement)) leaves.focus();
  };
  const choose = (at: number): void => {
    const leaf = book[at];
    if (leaf === undefined) return;
    leaves.mark(at);
    holdKeys();
    const failed = (error: unknown): void => {
      holdKeys();
      clear();
      stage.facts('');
      if (codeIn(error) === 'changed') changed = { error };
      const { problem, reason = 'broken', vars } = toldIn(error);
      const words = problem
        ? [problem.message, problem.fix].filter(Boolean).join(' ')
        : t(`look.why.${reason}`, vars as never);
      const why = make('p', undefined, [words]);
      why.setAttribute('role', 'alert');
      const again = (): void => {
        if (changed === undefined) choose(at);
        else hooks.anew(leaf.name);
      };
      scroller.append(make('div', 'nothing', [why, button(t('deck.retry'), again)]));
    };
    if (changed !== undefined) {
      failed(changed.error);
      return;
    }
    const drawn = show(leaf, failed);
    const mine = turn;
    word = setTimeout(() => {
      waiting.textContent = t('look.loading');
    }, QUIET_MS);
    drawn.catch((error: unknown) => {
      if (turn === mine && !signal.aborted) failed(error);
    });
  };
  const leaves = leavesOf({ names: book.map(({ name }) => name), panel, id, t, choose });
  stage.el.append(leaves.el, panel);
  const before = book.findIndex(({ name }) => name === hooks.open);
  const start = before < 0 ? first : before;
  choose(Math.max(0, Math.min(start, book.length - 1, MOST_LEAVES - 1)));
  return shown;
};
