// The chosen cell under the rows: all of its text, to read, to mark and to copy.

import { decimal } from '../../../parts/format';
import { asSeen } from '../../../parts/from-relay';
import { make } from '../dom';
import type { Stage } from '../viewer';
import type { Cell } from './book';
import { cut, MOST_READ, wordsOf } from './text';

/** How long the button says that it worked. */
const SAID_MS = 2000;
/** Of the name of a column. */
const MOST_NAME = 200;
/** What scrolls the text and does not move to another cell. */
const SCROLLING = /^(?:Arrow|Page|Home$|End$)/;

export const button = (words: string, press: () => void): HTMLButtonElement => {
  const made = make('button', 'act', [words]);
  made.type = 'button';
  made.addEventListener('click', press);
  return made;
};

export interface Chosen {
  readonly column: string;
  /** As it stands beside the row. */
  readonly row: number;
  /** `undefined`: its row is not here yet. */
  readonly cell: Cell | undefined;
}

export class Strip {
  readonly el: HTMLElement;
  /** The text of the chosen one is still on its way. */
  isWaiting = false;
  readonly #where = make('span', 'where');
  readonly #text = make('pre', 'chosenText');
  readonly #cut = make('p', 'note');
  readonly #copy: HTMLButtonElement;
  #whole = '';
  /** It is all that was read of the text, and not all of it. */
  #isPart = false;
  #timer: ReturnType<typeof setTimeout> | undefined;

  constructor(
    private readonly t: Stage['t'],
    close: () => void,
  ) {
    this.#copy = button(t('deck.copy'), () => void this.copy());
    const said = make('span', undefined, [this.#copy]);
    said.setAttribute('aria-live', 'polite');
    const head = make('div', 'chosenHead', [this.#where, said, button(t('deck.close'), close)]);
    this.#text.tabIndex = 0;
    this.#text.addEventListener('keydown', (event) => {
      if (SCROLLING.test(event.key)) event.stopPropagation();
    });
    this.el = make('section', 'chosen', [head, this.#text, this.#cut]);
  }

  show({ column, row, cell }: Chosen): void {
    const { t } = this;
    const where = t('look.grid.where', {
      column: cut(asSeen(column), MOST_NAME),
      row: String(row),
    });
    this.#where.textContent = where;
    this.#where.title = where;
    this.el.setAttribute('aria-label', where);
    this.#whole = wordsOf(cell, t('look.grid.none'));
    this.isWaiting = cell === undefined;
    this.#isPart = cell?.isCut === true;
    this.#text.textContent = this.isWaiting
      ? t('look.loading')
      : asSeen(cut(this.#whole, MOST_READ));
    this.#text.scrollTop = 0;
    if (cell?.is === undefined) delete this.#text.dataset.is;
    else this.#text.dataset.is = cell.is;
    this.#cut.textContent = this.#missing();
    this.#say(this.#ready());
  }

  /** What is not here of the text, if anything is not. */
  #missing(): string {
    const { t } = this;
    const { length } = this.#whole;
    if (length <= MOST_READ) return this.#isPart ? t('look.grid.part') : '';
    const many = {
      shown: decimal(t.locale, MOST_READ, 0),
      all: decimal(t.locale, length, 0),
    };
    return this.#isPart ? t('look.grid.partCut', many) : t('look.grid.cut', many);
  }

  /** What the button does. */
  #ready(): string {
    return this.t(this.#isPart ? 'look.grid.copyPart' : 'deck.copy');
  }

  /** Some of its text is, and the browser copies that. */
  get isMarked(): boolean {
    const marked = document.getSelection();
    return marked?.isCollapsed === false && marked.containsNode(this.#text, true);
  }

  /** All that was read of it, also what is too long to be shown. */
  async copy(): Promise<void> {
    if (this.isWaiting) return;
    const { t } = this;
    const whole = this.#whole;
    let words = t('deck.copied');
    try {
      await navigator.clipboard.writeText(asSeen(whole));
    } catch {
      // Not allowed here, or no https: it is marked, and Ctrl+C is one key away.
      if (whole === this.#whole) document.getSelection()?.selectAllChildren(this.#text);
      words = t(this.#missing() === '' ? 'look.grid.marked' : 'look.grid.markedPart');
    }
    // Meanwhile somebody may have gone on to another cell.
    if (whole !== this.#whole) return;
    this.#say(words);
    this.#timer = setTimeout(() => this.#say(this.#ready()), SAID_MS);
  }

  #say(words: string): void {
    clearTimeout(this.#timer);
    this.#copy.textContent = words;
  }

  dispose(): void {
    clearTimeout(this.#timer);
    this.#whole = '';
  }
}
