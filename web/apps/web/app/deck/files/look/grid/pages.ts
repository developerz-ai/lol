// The rows that are here, by the page. One page is asked for at a time, and always one that is in
// sight when its turn comes: whoever drags the bar through a million rows asks for a few pages, and
// not for each that flew by.
import type { Row, Table } from './book';

/** Rows of a page, and fewer when they are wide: a row of Excel can have 16,384 cells. */
const MOST_ROWS = 100;
const LEAST_ROWS = 10;
const MOST_CELLS = 20_000;
/** Kept, of those that are nearest. A window as high as four screens shows fewer. */
const MOST_PAGES = 40;

export const rowsPerPage = (columns: number): number =>
  Math.max(LEAST_ROWS, Math.min(MOST_ROWS, Math.floor(MOST_CELLS / Math.max(1, columns))));

export interface PagesInput {
  readonly table: Pick<Table, 'size' | 'rows'>;
  readonly per: number;
  /** The first page, by which the widths were found. */
  readonly first: readonly Row[];
  /** The rows from `from` to before `to` are here now. */
  readonly came: (from: number, to: number) => void;
  readonly failed: (error: unknown) => void;
}

export class Pages {
  readonly #kept = new Map<number, readonly Row[]>();
  #wanted: readonly number[] = [];
  #isBusy = false;

  constructor(private readonly input: PagesInput) {
    this.#kept.set(0, input.first);
  }

  /** `undefined`: it is not here yet. */
  row(at: number): Row | undefined {
    const { per } = this.input;
    const page = this.#kept.get(Math.floor(at / per));
    return page && (page[at % per] ?? []);
  }

  /** These are in sight, and `also` one that somebody waits for; what is in the middle comes first. */
  want(from: number, to: number, also?: number): void {
    const { per } = this.input;
    const middle = (from + to) / 2 / per - 0.5;
    const far = (page: number): number => Math.abs(page - middle);
    const [first, last] = [Math.floor(from / per), Math.ceil(to / per)];
    const pages = Array.from({ length: Math.max(0, last - first) }, (_, at) => first + at);
    this.#wanted = [
      ...pages.toSorted((a, b) => far(a) - far(b)),
      ...(also === undefined ? [] : [Math.floor(also / per)]),
    ];
    const kept = [...this.#kept.keys()].toSorted((a, b) => far(a) - far(b));
    for (const page of kept.slice(MOST_PAGES)) this.#kept.delete(page);
    void this.#ask();
  }

  /** What still comes is for nobody. */
  end(): void {
    this.#wanted = [];
    this.#kept.clear();
  }

  async #ask(): Promise<void> {
    if (this.#isBusy) return;
    this.#isBusy = true;
    const { table, per, came, failed } = this.input;
    const next = (): number | undefined => this.#wanted.find((page) => !this.#kept.has(page));
    for (let page = next(); page !== undefined; page = next()) {
      const from = page * per;
      const to = Math.min(table.size, from + per);
      try {
        const rows = await table.rows(from, to);
        // Whoever has scrolled on meanwhile is not shown them, nor told that they cannot be read.
        if (!this.#wanted.includes(page)) continue;
        this.#kept.set(page, rows);
        came(from, to);
      } catch (error) {
        if (!this.#wanted.includes(page)) continue;
        this.#wanted = [];
        failed(error);
      }
    }
    this.#isBusy = false;
  }
}
