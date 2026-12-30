// The connected pages of one member, and the one bound on what the relay holds for all of them
// together: bytes nobody has read yet, and terminals, of which each can hold megabytes.
import type { Page } from './page';
import { refuse } from './problem';

/** A few devices with a few tabs each. */
const MOST = 20;
export const MOST_WAITING = 32 * 1024 * 1024;
export const MOST_TERMINALS = 32;

/** For the closed page: come back later, which it does by itself. */
const CLOSE_BEHIND = 1013;

export class Pages implements Iterable<Page> {
  private readonly open = new Set<Page>();

  constructor(private readonly log: (line: string) => void) {}

  [Symbol.iterator](): Iterator<Page> {
    return this.open.values();
  }

  get any(): boolean {
    return this.open.size > 0;
  }

  add(page: Page): void {
    if (this.open.size >= MOST) {
      throw refuse(
        'too_many',
        `${MOST} pages of yours are connected to this relay already.`,
        'Close some of them.',
      );
    }
    this.open.add(page);
    page.onFull = () => this.weigh();
  }

  delete(page: Page): void {
    this.open.delete(page);
  }

  /** `why` is told to every page but this one. */
  close(code: number, why: string, but?: Page): void {
    for (const page of [...this.open]) {
      if (page === but) continue;
      page.close(code, why);
      this.open.delete(page);
    }
  }

  /** The one that lags most of those a caller can use, if one does. */
  private last(use: (page: Page) => boolean = () => true): Page | null {
    let last: Page | null = null;
    for (const page of this.open) {
      if (page.lags && page.waiting > (last?.waiting ?? 0) && use(page)) last = page;
    }
    return last;
  }

  /** The others go on: it is the one that lags who comes back and begins anew. */
  private drop(page: Page, what: string): void {
    this.log(`a page is ${Math.round(page.waiting / 1024)} KB behind and was closed: ${what}`);
    this.open.delete(page);
    page.close(CLOSE_BEHIND, 'too far behind');
  }

  /** Looked at when a page is full: while none is, all of them together are far below. */
  private weigh(): void {
    for (;;) {
      let waiting = 0;
      for (const page of this.open) waiting += page.waiting;
      const last = this.last();
      if (waiting <= MOST_WAITING || last === null) return;
      this.drop(last, 'too much waited for all pages of this member');
    }
  }

  /** Before one more is opened. One page that hangs does not keep them from the others. */
  checkTerminals(page: Page): void {
    let count = 0;
    for (const { terminals } of this.open) count += terminals;
    if (count < MOST_TERMINALS) return;
    const last = this.last((one) => one !== page && one.terminals > 0);
    if (last !== null) {
      this.drop(last, 'this member has all terminals open');
      return;
    }
    throw refuse(
      'too_many',
      `${MOST_TERMINALS} terminals of yours are open on this relay already.`,
      'Close some of them, here or on another device.',
    );
  }
}
