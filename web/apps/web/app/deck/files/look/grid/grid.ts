// The rows of one table: a real table, of which only the part near the view is on the page. Above and
// below it are two empty rows as tall as all that is not drawn, so that the head and the numbers of
// the rows keep their place by the stylesheet alone, however fast somebody scrolls.
import { asSeen } from '../../../parts/from-relay';
import { make } from '../dom';
import type { Stage } from '../viewer';
import type { Row, Table } from './book';
import { between, edgesOf, widthsOf } from './columns';
import { isCopy, type Place, stepOf } from './keys';
import { Pages } from './pages';
import { Strip } from './strip';
import { brief, cut, wordsOf } from './text';
import { Track } from './track';

/** As many as Excel has. Each has a width, whether it is drawn or not. */
export const MOST_COLUMNS = 16_384;
/** Drawn beside what is in sight. Of the rows more are drawn when half of these are left. */
const ROWS_BESIDE = 20;
const COLUMNS_BESIDE = 3;
/** After the last step the bar is put where the rows are. */
const SETTLED_MS = 150;
/** In pixels, before the page has drawn anything that can be measured. */
const GUESS = { tall: 28, digit: 7.5 };
const DIGITS = 100;
/** The room at both sides of a number of a row, in digits. */
const ROOM = 3;
const MOST_TITLE = 1_000;

export interface GridInput {
  readonly table: Table;
  /** The first page of it, and how many rows a page has. */
  readonly first: readonly Row[];
  readonly per: number;
  /** For the ear. */
  readonly label: string;
  /** Begins the names of elements that are this grid's alone. */
  readonly id: string;
  /** The element that has the note of the table. */
  readonly remark: HTMLElement;
  /** Empty, and on the page. */
  readonly scroller: HTMLElement;
  readonly t: Stage['t'];
  /** Rows that were asked for later cannot be read. */
  readonly failed: (error: unknown) => void;
}

interface Line {
  readonly el: HTMLTableRowElement;
  readonly cells: readonly HTMLTableCellElement[];
}
/** From the first to before the second. */
type Span = readonly [from: number, to: number];

const NONE: Span = [0, 0];

const pixels = (length: number): string => `${length}px`;

const say = (el: HTMLElement, attributes: Readonly<Record<string, string>>): void => {
  for (const [name, value] of Object.entries(attributes)) el.setAttribute(name, value);
};

/** Stands for the cells that are not drawn. */
const gap = (): HTMLTableCellElement => {
  const cell = make('td');
  cell.dataset.gap = 'true';
  cell.setAttribute('aria-hidden', 'true');
  return cell;
};

const gapRow = (): HTMLTableRowElement => {
  const row = make('tr', undefined, [gap()]);
  row.setAttribute('aria-hidden', 'true');
  return row;
};

export class Grid {
  readonly #table = make('table', 'table');
  readonly #widths = make('colgroup');
  readonly #head = make('tr');
  readonly #body = make('tbody');
  readonly #above = gapRow();
  readonly #below = gapRow();
  /** Some digits that nobody sees: how wide one is. */
  readonly #ruler = make('span', 'ruler', ['0'.repeat(DIGITS)]);
  readonly #lines = new Map<number, Line>();
  /** Where a cell that is on the page stands in the table. */
  readonly #places = new WeakMap<EventTarget, Place>();
  readonly #closed = new AbortController();
  readonly #watch = new ResizeObserver(() => this.#fit());
  readonly #pages: Pages;
  readonly #strip: Strip;
  readonly #names: readonly string[];
  /** Of each column, in digits. */
  readonly #digits: readonly number[];

  /** Of a row and of a digit, in pixels. */
  #tall = GUESS.tall;
  #digit = 0;
  /** Of the numbers of the rows. */
  #aside = 0;
  /** Where each column begins, in pixels after them. */
  #edges: readonly number[] = [0];
  #track = new Track(0, 1);
  /** What is drawn. */
  #rows: Span = NONE;
  #columns: Span = NONE;
  #chosen: Place | undefined;
  #marked: HTMLElement | undefined;
  #later: ReturnType<typeof setTimeout> | undefined;

  constructor(private readonly input: GridInput) {
    const { table, first, per, scroller, t } = input;
    this.#names = table.columns.slice(0, MOST_COLUMNS);
    this.#digits = widthsOf(this.#names, first);
    this.#strip = new Strip(t, () => this.#close());
    this.#pages = new Pages({
      table,
      per,
      first,
      came: (from, to) => this.#came(from, to),
      failed: input.failed,
    });

    this.#head.setAttribute('aria-rowindex', '1');
    this.#body.append(this.#above, this.#below);
    this.#table.append(this.#widths, make('thead', undefined, [this.#head]), this.#body);
    this.#table.tabIndex = 0;
    say(this.#table, {
      role: 'grid',
      'aria-readonly': 'true',
      'aria-label': input.label,
      'aria-rowcount': String(table.size + 1),
      'aria-colcount': String(this.#names.length + 1),
    });
    if (table.note !== undefined) say(this.#table, { 'aria-describedby': input.remark.id });
    scroller.append(this.#table);

    const { signal } = this.#closed;
    scroller.addEventListener('scroll', this.#scrolled, { passive: true, signal });
    this.#table.addEventListener('keydown', this.#key, { signal });
    this.#table.addEventListener('click', this.#press, { signal });
    this.#layColumns(NONE);
    this.#fit();
    this.#watch.observe(scroller);
  }

  /** To the cell beside the chosen one; to the first in sight when there is none. */
  move(x: number, y: number): void {
    const { row, column } = this.#chosen ?? this.#corner();
    this.#choose(
      this.#chosen === undefined ? { row, column } : { row: row + y, column: column + x },
    );
  }

  dispose(): void {
    this.#closed.abort();
    this.#watch.disconnect();
    clearTimeout(this.#later);
    this.#pages.end();
    this.#strip.dispose();
    this.#strip.el.remove();
    this.#table.remove();
  }

  /** The room for rows and columns, beside the head and the numbers. */
  get #view(): { readonly wide: number; readonly tall: number } {
    const { clientWidth, clientHeight } = this.input.scroller;
    return {
      wide: Math.max(1, clientWidth - this.#aside),
      tall: Math.max(1, clientHeight - this.#tall),
    };
  }

  /** The window or its letters have another size: the first row in sight stays the first. */
  #fit(): void {
    const { size } = this.input.table;
    const digit = this.#ruler.offsetWidth / DIGITS || GUESS.digit;
    if (digit !== this.#digit) {
      this.#digit = digit;
      this.#aside = Math.ceil((ROOM + String(size).length) * digit);
      this.#edges = edgesOf(this.#digits.map((width) => Math.ceil(width * digit)));
      this.#table.style.width = pixels(this.#aside + (this.#edges.at(-1) ?? 0));
      this.#columns = NONE;
    }
    const first = this.#track.top / this.#tall;
    this.#tall = this.#head.offsetHeight || GUESS.tall;
    this.#table.style.setProperty('--tall', pixels(this.#tall));
    this.#track = new Track(size * this.#tall, this.#view.tall);
    // Before it is scrolled to a place it has to be as tall as that.
    this.#spread();
    this.#go(first * this.#tall);
    this.#draw(true);
  }

  readonly #scrolled = (): void => {
    this.#track.scrolled(this.input.scroller.scrollTop);
    if (this.#track.isNearFalseEnd) this.#go(this.#track.top);
    this.#draw();
    if (!this.#track.isShort) return;
    clearTimeout(this.#later);
    this.#later = setTimeout(() => {
      this.#go(this.#track.top);
      this.#draw();
    }, SETTLED_MS);
  };

  #go(top: number): void {
    this.input.scroller.scrollTop = this.#track.go(top);
  }

  /** `isAnew`: as many rows as this window needs, also when there are enough. */
  #draw(isAnew = false): void {
    const { scroller, table } = this.input;
    const { wide, tall } = this.#view;
    const { top } = this.#track;
    const [left, right] = between(this.#edges, scroller.scrollLeft, scroller.scrollLeft + wide);
    if (left < this.#columns[0] || right > this.#columns[1]) {
      this.#layRows(NONE);
      this.#layColumns([
        Math.max(0, left - COLUMNS_BESIDE),
        Math.min(this.#names.length, right + COLUMNS_BESIDE),
      ]);
    }
    const near = (beside: number): Span => [
      Math.max(0, Math.floor(top / this.#tall) - beside),
      Math.min(table.size, Math.ceil((top + tall) / this.#tall) + beside),
    ];
    const [from, to] = near(ROWS_BESIDE / 2);
    if (isAnew || from < this.#rows[0] || to > this.#rows[1]) this.#layRows(near(ROWS_BESIDE));
    this.#spread();
    this.#mark();
    this.#pages.want(...this.#rows, this.#strip.isWaiting ? this.#chosen?.row : undefined);
  }

  /** What is drawn stands where the box is scrolled to, and the empty rows make up for the rest. */
  #spread(): void {
    const { top, place, box } = this.#track;
    const [from, to] = this.#rows;
    const rest = box - (to - from) * this.#tall;
    const above = Math.min(rest, Math.max(0, place + from * this.#tall - top));
    this.#above.style.height = pixels(above);
    this.#below.style.height = pixels(rest - above);
  }

  #layColumns(span: Span): void {
    this.#columns = span;
    const [from, to] = span;
    const drawn = this.#names.slice(from, to);
    const width = (length?: number): HTMLElement => {
      const column = make('col');
      if (length !== undefined) column.style.width = pixels(length);
      return column;
    };
    const edge = (at: number): number => this.#edges[at] ?? 0;
    this.#widths.replaceChildren(
      width(this.#aside),
      width(edge(from)),
      ...drawn.map((_, at) => width(edge(from + at + 1) - edge(from + at))),
      // The rest, whatever is left of the window or of the columns.
      width(),
    );
    const corner = make('th', undefined, [this.#ruler]);
    say(corner, {
      scope: 'col',
      'aria-colindex': '1',
      'aria-label': this.input.t('look.grid.row'),
    });
    this.#head.replaceChildren(
      corner,
      gap(),
      ...drawn.map((name, at) => {
        const head = make('th', undefined, [brief(name)]);
        head.title = asSeen(cut(name, MOST_TITLE));
        say(head, { scope: 'col', 'aria-colindex': String(from + at + 2) });
        if (this.#isOfNumbers(from + at)) head.dataset.is = 'number';
        return head;
      }),
      gap(),
    );
  }

  #layRows(span: Span): void {
    this.#rows = span;
    const [from, to] = span;
    for (const [at, line] of this.#lines) {
      if (at >= from && at < to) continue;
      line.el.remove();
      this.#lines.delete(at);
    }
    let last = this.#above;
    for (let at = from; at < to; at += 1) {
      const known = this.#lines.get(at);
      const { el } = known ?? this.#lineAt(at);
      if (known === undefined) last.after(el);
      last = el;
    }
  }

  #lineAt(row: number): Line {
    const number = make('th', undefined, [String(row + 1)]);
    say(number, { scope: 'row', 'aria-colindex': '1' });
    const [from, to] = this.#columns;
    const cells = Array.from({ length: to - from }, (_, at) => {
      const cell = make('td');
      cell.setAttribute('aria-colindex', String(from + at + 2));
      this.#places.set(cell, { row, column: from + at });
      return cell;
    });
    const el = make('tr', undefined, [number, gap(), ...cells, gap()]);
    el.setAttribute('aria-rowindex', String(row + 2));
    const line = { el, cells };
    this.#lines.set(row, line);
    this.#fill(row, line);
    return line;
  }

  #fill(at: number, { el, cells }: Line): void {
    const row = this.#pages.row(at);
    if (row === undefined) el.setAttribute('aria-busy', 'true');
    else el.removeAttribute('aria-busy');
    for (const [index, cell] of cells.entries()) {
      const one = row?.[this.#columns[0] + index];
      const words = brief(wordsOf(one, this.input.t('look.grid.none')), one?.isCut);
      cell.textContent = row === undefined ? '…' : words;
      if (one?.is !== undefined) cell.dataset.is = one.is;
      // Where the number would be that is missing.
      if (one?.is === 'none' && this.#isOfNumbers(this.#columns[0] + index)) cell.dataset.end = '';
    }
  }

  /** As far as the first rows tell. */
  #isOfNumbers(column: number): boolean {
    return this.input.first.some((row) => row[column]?.is === 'number');
  }

  #came(from: number, to: number): void {
    for (const [at, line] of this.#lines) if (at >= from && at < to) this.#fill(at, line);
    if (this.#strip.isWaiting && this.#chosen !== undefined) this.#tell(this.#chosen);
  }

  /** The first cell of which all is in sight. */
  #corner(): Place {
    const { scrollLeft } = this.input.scroller;
    const [column] = between(this.#edges, scrollLeft, scrollLeft);
    const isCut = (this.#edges[column] ?? 0) < scrollLeft;
    return { row: Math.ceil(this.#track.top / this.#tall), column: isCut ? column + 1 : column };
  }

  readonly #press = ({ target }: Event): void => {
    const place = target === null ? undefined : this.#places.get(target);
    if (place !== undefined) this.#choose(place);
  };

  readonly #key = (event: KeyboardEvent): void => {
    const page = Math.max(1, Math.floor(this.#view.tall / this.#tall));
    const isCopied = this.#chosen !== undefined && isCopy(event) && !this.#strip.isMarked;
    const to = stepOf(event, this.#chosen, { corner: this.#corner(), page });
    if (isCopied) void this.#strip.copy();
    else if (to !== undefined) this.#choose(to);
    else return;
    event.preventDefault();
    // Else the frame moves it once more.
    event.stopPropagation();
  };

  #choose({ row, column }: Place): void {
    const { size } = this.input.table;
    if (size === 0) return;
    const isFirst = this.#chosen === undefined;
    const to = {
      row: Math.max(0, Math.min(size - 1, row)),
      column: Math.max(0, Math.min(this.#names.length - 1, column)),
    };
    this.#chosen = to;
    this.#tell(to);
    // The keys go on from here, whatever had them.
    this.#table.focus({ preventScroll: true });
    if (isFirst) {
      this.input.scroller.after(this.#strip.el);
      this.#fit();
    }
    this.#reveal(to);
    this.#draw();
  }

  #close(): void {
    this.#chosen = undefined;
    this.#strip.el.remove();
    this.#table.focus({ preventScroll: true });
    this.#fit();
  }

  #reveal({ row, column }: Place): void {
    const { scroller } = this.input;
    const { wide, tall } = this.#view;
    const [above, below] = [row * this.#tall, (row + 1) * this.#tall];
    const { top } = this.#track;
    if (above < top) this.#go(above);
    else if (below > top + tall) this.#go(below - tall);
    const [left = 0, right = 0] = this.#edges.slice(column, column + 2);
    if (left < scroller.scrollLeft) scroller.scrollLeft = left;
    else if (right > scroller.scrollLeft + wide) scroller.scrollLeft = Math.min(left, right - wide);
  }

  #tell({ row, column }: Place): void {
    const cells = this.#pages.row(row);
    this.#strip.show({
      column: this.#names[column] || String(column + 1),
      row: row + 1,
      cell: cells && (cells[column] ?? { text: '' }),
    });
  }

  /** The chosen cell, if it is on the page: a screen reader follows it by its name. */
  #mark(): void {
    const { row, column } = this.#chosen ?? { row: -1, column: 0 };
    const cell = this.#lines.get(row)?.cells[column - this.#columns[0]];
    if (cell === this.#marked) return;
    this.#marked?.removeAttribute('aria-selected');
    this.#marked?.removeAttribute('id');
    this.#marked = cell;
    if (cell === undefined) {
      this.#table.removeAttribute('aria-activedescendant');
      return;
    }
    const id = `${this.input.id}-cell`;
    say(cell, { 'aria-selected': 'true', id });
    this.#table.setAttribute('aria-activedescendant', id);
  }
}
