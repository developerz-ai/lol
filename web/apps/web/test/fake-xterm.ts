// xterm without a screen: it keeps what it was told, and does what the real one would do when a
// test presses, scrolls or selects.
import type { ITerminalOptions } from '@xterm/xterm';
import type { Xterm } from '../app/deck/term/screen';

type Listener = (text: string) => void;

export class FakeTerminal {
  readonly options: ITerminalOptions;
  readonly unicode = { activeVersion: '6' };
  readonly modes = { mouseTrackingMode: 'none', applicationCursorKeysMode: false };
  readonly buffer = {
    active: {
      type: 'normal',
      viewportY: 100,
      baseY: 100,
      cursorX: 0,
      cursorY: 0,
      getLine: (row: number) => ({
        translateToString: (_trim = false, from = 0, to?: number) =>
          (this.lines[row] ?? '').slice(from, to),
      }),
    },
  };
  readonly textarea = { setAttribute: (name: string, value: string) => (this.field[name] = value) };
  readonly parser = {
    registerOscHandler: (id: number, run: (data: string) => boolean) => this.osc.set(id, run),
  };
  cols = 80;
  rows = 24;

  /** What was written on it, as text. */
  written = '';
  /** Lines by their number in the buffer, for the selection. */
  readonly lines: Record<number, string> = {};
  readonly field: Record<string, string> = {};
  readonly osc = new Map<number, (data: string) => boolean>();
  readonly addons: unknown[] = [];
  scrolled = 0;
  focused = 0;
  selected = '';
  disposed = false;
  /** What the page's own keys are asked first. */
  key: (event: KeyboardEvent) => boolean = () => true;
  readonly #data: Listener[] = [];
  readonly #pictures: (() => void)[] = [];

  constructor(options: ITerminalOptions) {
    this.options = options;
  }

  loadAddon(addon: { activate?: (terminal: FakeTerminal) => void }): void {
    addon.activate?.(this);
    this.addons.push(addon);
  }
  /** Opens a link that a program made: any words over any address (OSC 8). */
  activate(link: string): void {
    this.options.linkHandler?.activate(null as never, link, null as never);
  }
  open(el: { ownerDocument?: Document }): void {
    el.ownerDocument?.createElement('style');
  }
  onData(listener: Listener): void {
    this.#data.push(listener);
  }
  onBinary(): void {}
  onRender(listener: () => void): void {
    this.#pictures.push(listener);
  }
  /** Drawn anew: scrolled, for one. */
  render(): void {
    for (const listener of this.#pictures) listener();
  }
  attachCustomKeyEventHandler(run: (event: KeyboardEvent) => boolean): void {
    this.key = run;
  }
  write(data: Uint8Array | string, drawn?: () => void): void {
    this.written += typeof data === 'string' ? data : new TextDecoder().decode(data);
    drawn?.();
  }
  input(text: string): void {
    for (const listener of this.#data) listener(text);
  }
  paste(text: string): void {
    this.input(`<paste>${text}</paste>`);
  }
  resize(cols: number, rows: number): void {
    this.cols = cols;
    this.rows = rows;
  }
  scrollLines(lines: number): void {
    this.scrolled += lines;
  }
  select(col: number, row: number, length: number): void {
    this.selected = (this.lines[row] ?? '').slice(col, col + length);
  }
  getSelection(): string {
    return this.selected;
  }
  focus(): void {
    this.focused += 1;
  }
  dispose(): void {
    this.disposed = true;
  }
}

export interface FakeXterm {
  /** Every terminal made, oldest first. */
  readonly terminals: FakeTerminal[];
  /** The room each has; `undefined`: it cannot tell. */
  room: { cols: number; rows: number } | undefined;
  /** The room with a graphics card, whose letters are whole pixels wide; unset: the same. */
  drawn: { cols: number; rows: number } | undefined;
  /** Whether the page gets a graphics card. */
  card: boolean;
  /** How many draw with the graphics card now. */
  cards: number;
  /** The card is taken away, as a browser does it with one page of many. */
  loseCard(): void;
  /** Opens a link that stands in the text. */
  follow(link: string): void;
  readonly module: Xterm;
}

export const fakeXterm = (): FakeXterm => {
  const terminals: FakeTerminal[] = [];
  const lost: (() => void)[] = [];
  const links: ((event: null, link: string) => void)[] = [];
  const fake = {
    room: { cols: 100, rows: 30 } as FakeXterm['room'],
    drawn: undefined as FakeXterm['drawn'],
    card: true,
    cards: 0,
  };
  const module = {
    Terminal: class extends FakeTerminal {
      constructor(options: ITerminalOptions) {
        super(options);
        terminals.push(this);
      }
    },
    FitAddon: class {
      proposeDimensions = () => (fake.cards > 0 ? (fake.drawn ?? fake.room) : fake.room);
    },
    Unicode11Addon: class {},
    WebLinksAddon: class {
      constructor(run: (event: null, link: string) => void) {
        links.push(run);
      }
    },
    WebglAddon: class {
      activate(): void {
        // As xterm's own: it throws where there is no card.
        if (!fake.card) throw new DOMException('WebGL2 is not there', 'NotSupportedError');
        fake.cards += 1;
      }
      onContextLoss(run: () => void): void {
        lost.push(run);
      }
      dispose(): void {
        fake.cards -= 1;
      }
    },
  };
  return Object.assign(fake, {
    terminals,
    loseCard: () => lost.at(-1)?.(),
    follow: (link: string) => links.at(-1)?.(null, link),
    // What the page uses of it, not all it has.
    module: module as unknown as Xterm,
  });
};
