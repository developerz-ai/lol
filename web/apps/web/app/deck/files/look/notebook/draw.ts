// The cells of a notebook as elements, one under the other, each with what it gave. Every string is a
// text node; what would have to run to be seen, HTML and scripts, is named and not shown.
import { parseMarkdown } from '@ultimat3/ui';
import { decimal } from '../../../parts/format';
import { dataType } from '../data';
import { make } from '../dom';
import { Paper } from '../markdown/paper';
import type { Wanted } from '../markdown/pictures';
import type { Stage } from '../viewer';
import { apart } from './apart';
import { type Cell, cellIn, type Loose, looseIn, type Output, textIn } from './book';
import { clean } from './clean';
import { attachmentAt, pictureAtData, pictureIn } from './held';
import { jsonIn } from './json';
import { printed } from './print';
import { type Field, hasTable, type Rows, rowsIn } from './rows';

/** Letters of all that is shown at first. After them the notebook ends with a line that says so. */
const MOST_LETTERS = 2_000_000;
/** An element is as much as so many: a browser lays out a hundred thousand of them in two seconds. */
const ELEMENT = 20;
/** What is around each cell and each output, whatever is in it. */
const EACH = 10 * ELEMENT;
/** Letters gone through to find what is shown, in tables and in what was printed: a second of them. */
const MOST_LOOKED = 8_000_000;
/** A cell with more than that was written by a machine: it is shown as it is, and folded. */
const LONGEST = 60_000;
/** Lines and letters of an output before somebody asks for the rest, and then. */
const FOLDED = [40, 8_000] as const;
const OPEN = [20_000, 1_000_000] as const;
const MOST_ALT = 200;
const WIDEST = 4_000;

/** What Python writes of a thing that has no words: `<IPython.core.display.HTML object>`. */
const NO_WORDS = /^<[\w.]+(?: object)?(?: at 0x[\da-f]+)?>$/i;
const NUMBER = /^[-+−]?(?:[\d.,]+(?:e[-+]?\d+)?\s?%?|nan|inf)$/i;
const KINDS: Readonly<Record<string, string>> = {
  'text/html': 'HTML',
  'application/javascript': 'JavaScript',
  'text/javascript': 'JavaScript',
  'application/pdf': 'PDF',
};

const isNumber = ({ text, isHead }: Field): boolean => !isHead && NUMBER.test(text);

const linesOf = (rows: Rows['rows']): readonly HTMLTableRowElement[] => {
  const first = rows.find((row) => !row.every(({ isHead }) => isHead)) ?? [];
  return rows.map((row) => {
    const isTop = row.every(({ isHead }) => isHead);
    // A name over numbers stands where they do.
    const under = isTop && row.length === first.length ? first : row;
    const fields = row.map(({ text, isHead, across, down }, at) => {
      const field = make(isHead ? 'th' : 'td', undefined, [text]);
      field.colSpan = across;
      field.rowSpan = down;
      if (isHead) field.scope = isTop ? 'col' : 'row';
      field.dataset.align = under[at] !== undefined && isNumber(under[at]) ? 'end' : 'start';
      return field;
    });
    return make('tr', undefined, fields);
  });
};

export class Sheet {
  readonly #paper: Paper;
  /** Of the cell that is drawn now. */
  #attachments: Loose = {};
  #room = MOST_LETTERS;
  #sight = MOST_LOOKED;
  #isFull = false;

  constructor(
    private readonly stage: Stage,
    private readonly ending: string,
  ) {
    this.#paper = new Paper(stage, (address) => this.#held(address));
  }

  get pictures(): Map<Element, Wanted> {
    return this.#paper.pictures;
  }

  draw(cells: readonly unknown[]): readonly HTMLElement[] {
    const drawn: HTMLElement[] = [];
    for (const value of cells) {
      if (!this.#fits(EACH)) break;
      const cell = cellIn(value);
      if (cell.is === 'code') drawn.push(...this.#code(cell));
      else if (cell.is === 'raw') drawn.push(...this.#raw(cell.text));
      else {
        this.#attachments = cell.attachments;
        drawn.push(...this.#markdown(cell.text));
      }
    }
    return this.#isFull ? [...drawn, this.#note(this.stage.t('look.notebook.rest'))] : drawn;
  }

  /** Whether there is room for so much more. After the first for which there is none nothing is drawn. */
  #fits(letters: number): boolean {
    this.#room -= letters;
    this.#isFull ||= this.#room < 0;
    return !this.#isFull;
  }

  /** What is coloured or read as Markdown: nobody knows before how many elements that is. */
  #counted(drawn: HTMLElement): HTMLElement {
    this.#room -= ELEMENT * drawn.querySelectorAll('*').length;
    return drawn;
  }

  #note(words: string): HTMLElement {
    return make('p', 'note', [words]);
  }

  #held(address: string): Wanted | undefined {
    const { signal, t } = this.stage;
    const words = t('look.notebook.lost');
    const picture =
      dataType(address) === undefined
        ? attachmentAt(this.#attachments, address, signal)
        : pictureAtData(address, signal);
    return picture && { ...picture, words };
  }

  #markdown(written: string): readonly HTMLElement[] {
    const own = apart(written, LONGEST);
    if (own === undefined) return this.#raw(written);
    const { text, letters, back } = own;
    if (text.trim() === '' || !this.#fits(letters)) return [];
    const blocks = this.#paper.blocks(back(parseMarkdown(text)));
    return [this.#counted(make('div', 'written', blocks))];
  }

  #raw(text: string): readonly HTMLElement[] {
    const lines = this.#print(text);
    return lines.length === 0 ? [] : [make('div', 'written', lines)];
  }

  #code({ text, run, outputs }: Cell): readonly HTMLElement[] {
    const said = this.#said(text);
    const came: HTMLElement[] = [];
    for (const output of outputs) {
      if (!this.#fits(EACH)) break;
      came.push(...this.#output(output));
    }
    if (said.length + came.length === 0) return [];
    const parts = came.length === 0 ? said : [...said, make('div', 'came', came)];
    const number = make('span', 'run', [`[${run ?? ' '}]`]);
    return [make('div', 'ran', [number, make('div', undefined, parts)])];
  }

  /** The code itself. */
  #said(source: string): readonly HTMLElement[] {
    if (source.length > LONGEST) return this.#print(source);
    const text = clean(source);
    if (text.trim() === '' || !this.#fits(text.length)) return [];
    return [this.#counted(this.#paper.code(text, this.ending))];
  }

  #output(output: Output): readonly HTMLElement[] {
    const { t } = this.stage;
    if (output.is === 'data') return this.#data(output.data, output.metadata);
    if (output.is === 'printed') {
      const lines = this.#print(output.parts.join(''));
      if (!output.isError || lines.length === 0) return lines;
      const said = make('div', 'aside', [make('p', 'note', [t('look.notebook.stderr')]), ...lines]);
      return [said];
    }
    const head = [output.name, output.message].filter((words) => words !== '').join(': ');
    const lines = [...this.#print(head), ...this.#print(output.trace)];
    if (lines.length === 0) return [];
    const wrong = make('div', 'aside', lines);
    wrong.dataset.is = 'error';
    return [wrong];
  }

  /** What was printed, folded where it is long. */
  #print(text: string): readonly HTMLElement[] {
    const first = printed(text, ...FOLDED);
    this.#sight -= first.looked;
    if (this.#sight < 0) this.#isFull = true;
    if (first.isAll && first.text.trim() === '') return [];
    if (!this.#fits(first.text.length)) return [];
    const pre = make('pre', 'print', [first.text]);
    if (first.isAll) return [pre];
    const more = this.#more(first.lines, () => {
      const all = printed(text, ...OPEN);
      pre.textContent = all.text;
      if (!all.isAll) more.after(this.#note(this.stage.t('look.notebook.rest')));
      return pre;
    });
    return [pre, more];
  }

  /** `open` shows the rest and answers what has it: the focus goes there when the button is gone. */
  #more(count: number, open: () => HTMLElement): HTMLElement {
    const { t } = this.stage;
    const many = decimal(t.locale, count, 0);
    const more = make('button', 'unfold', [t('look.notebook.more', { count, many })]);
    more.type = 'button';
    more.addEventListener('click', () => {
      const all = open();
      more.remove();
      all.tabIndex = -1;
      all.focus({ preventScroll: true });
    });
    return more;
  }

  /** The same thing in several types: the best that is safe here. */
  #data(data: Loose, metadata: Loose): readonly HTMLElement[] {
    const plain = textIn(data['text/plain']);
    const picture = this.#picture(data, metadata, plain);
    if (picture !== undefined) return picture;
    const rows = this.#rows(textIn(data['text/html']));
    if (rows !== undefined) return this.#table(rows);
    const markdown = textIn(data['text/markdown']);
    if (markdown.trim() !== '') {
      this.#attachments = {};
      return this.#markdown(markdown);
    }
    const json = jsonIn(data['application/json']);
    if (json !== undefined) return this.#print(json);
    const [other] = Object.keys(data).filter((type) => type !== 'text/plain');
    if (plain.trim() !== '' && (other === undefined || !NO_WORDS.test(plain.trim()))) {
      return this.#print(plain);
    }
    const formula = textIn(data['text/latex']);
    if (formula.trim() !== '') return this.#print(formula);
    if (other === undefined) return [];
    const kind = (Object.hasOwn(KINDS, other) && KINDS[other]) || clean(other.slice(0, MOST_ALT));
    return [this.#note(this.stage.t('look.notebook.notShown', { kind }))];
  }

  /** The table in it, when there is one and still time to look for it. */
  #rows(html: string): Rows | undefined {
    if (!hasTable(html) || html.length > this.#sight) return undefined;
    this.#sight -= html.length;
    return rowsIn(html);
  }

  #picture(data: Loose, metadata: Loose, plain: string): readonly HTMLElement[] | undefined {
    const { signal, t } = this.stage;
    const picture = pictureIn(data, signal);
    if (picture === undefined) return undefined;
    const image = make('img', 'plot');
    image.alt = clean(plain.slice(0, MOST_ALT)).trim() || t('look.type.image');
    // Drawn with more dots than it is wide, for a fine screen.
    const { width } = looseIn(metadata[picture.type]);
    if (typeof width === 'number' && width >= 1) image.width = Math.min(WIDEST, Math.round(width));
    // Its ink is light, and it says so.
    if (metadata.needs_background === 'dark') image.dataset.on = 'dark';
    this.pictures.set(image, { ...picture, words: t('look.notebook.lost') });
    return [image];
  }

  #table({ rows, words }: Rows): readonly HTMLElement[] {
    const fields = rows.flat();
    const letters = fields.reduce((sum, { text }) => sum + text.length + ELEMENT, words.length);
    if (!this.#fits(letters)) return [];
    const lines = linesOf(rows);
    const wide = make('div', 'wide', [make('table', undefined, [make('tbody', undefined, lines)])]);
    wide.tabIndex = 0;
    const [most] = FOLDED;
    const rest = lines.slice(most);
    for (const line of rest) line.hidden = true;
    const more = this.#more(lines.length, () => {
      for (const line of rest) line.hidden = false;
      return wide;
    });
    return [
      wide,
      ...(rest.length === 0 ? [] : [more]),
      ...(words === '' ? [] : [this.#note(words)]),
    ];
  }
}
