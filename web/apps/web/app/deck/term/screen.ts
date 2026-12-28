// xterm, dressed for this page: its colours, its keys, a finger that scrolls, copy and paste. All
// that knows xterm's API is here; what it is attached to is `attach.ts`.
import type { ITheme, Terminal } from '@xterm/xterm';
import { asSeen } from '../parts/from-relay';
import { type Card, lettersAhead } from './ahead';
import type { Paper, Size } from './attach';
import { answerTo } from './desk-keys';
import { fontFor, pinched } from './fit';
import { type BarKey, barKey } from './keys';
import { type PathHost, type PathLinks, pathLinks } from './path-links';
import { type Cell, type Span, spanTo, wordAt } from './select';
import { withSheets } from './sheets';
import { CONTRAST } from './theme';
import { type Finger, swung, type TouchActions, touching } from './touch';

/** What a terminal is made of. */
export interface Xterm {
  readonly Terminal: typeof import('@xterm/xterm').Terminal;
  readonly FitAddon: typeof import('@xterm/addon-fit').FitAddon;
  readonly Unicode11Addon: typeof import('@xterm/addon-unicode11').Unicode11Addon;
  readonly WebLinksAddon: typeof import('@xterm/addon-web-links').WebLinksAddon;
  readonly WebglAddon: typeof import('@xterm/addon-webgl').WebglAddon;
}

/** What the page has and a test plays. */
export interface ScreenHost {
  readonly page: Document;
  readonly mac: boolean;
  /** A finger is what points here. */
  readonly hand: boolean;
  readonly theme: () => ITheme;
  readonly font: string;
  readonly copy: (text: string) => void;
  /** Whatever a program called a link: it may be no web page. */
  readonly visit: (link: string) => void;
  readonly paths: PathHost;
  readonly later: (fn: () => void, ms: number) => () => void;
  readonly now: () => number;
  /** Calls `tick` once a frame until the returned function is called. */
  readonly frames: (tick: (ms: number) => void) => () => void;
}

export interface ScreenOptions {
  readonly el: HTMLElement;
  readonly xterm: Xterm;
  readonly host: ScreenHost;
  /** What was typed, pasted, or asked back by a program. */
  readonly onInput: (text: string) => void;
  readonly onSize: (size: Size) => void;
  /** Chosen with two fingers. */
  readonly onFont: (size: number) => void;
}

export interface Screen extends Paper {
  /** Takes the room it has now; does nothing while it has none. */
  fit(font: number | null): void;
  /** Only one that is seen draws with the graphics card: a page may not have many. */
  show(on: boolean): void;
  restyle(): void;
  focus(): void;
  press(key: BarKey, ctrl: boolean): void;
  type(text: string): void;
  paste(text: string): void;
  /** What was typed last does not get there. */
  cut(): void;
  dispose(): void;
}

/** Width of a letter as a share of its size, until the first one was measured. */
const ADVANCE = 0.6;
const SCROLLBACK = 10_000;
/** A second press within this marks a word: until then the first one may be half of that. */
const TWICE_MS = 250;

/**
 * OSC 52, what a program on the box asks to be copied: `c;<base64>`. Asking back gets nothing.
 * Without the signs nobody sees: it is pasted anywhere, also into a shell of one's own.
 */
export const copied = (data: string): string | null => {
  const text = data.slice(data.indexOf(';') + 1);
  if (text === '' || text === '?') return null;
  try {
    const bytes = Uint8Array.from(atob(text), (char) => char.charCodeAt(0));
    return asSeen(new TextDecoder().decode(bytes));
  } catch {
    return null;
  }
};

/**
 * What a program gets of a clipboard, which any page can have filled: no control signs, as other
 * terminals do it. With an escape a text ends the paste by itself, and what stands after it runs.
 */
export const pasted = (text: string): string =>
  // biome-ignore lint/suspicious/noControlCharactersInRegex: these are the ones to take out
  text.replace(/[\u0000-\u0008\u000b\u000c\u000e-\u001f\u007f-\u009f]/g, '');

/** Copying in a program is the answer to a key or the mouse. A box that does it by itself gets nothing. */
const justActed = (): boolean => globalThis.navigator?.userActivation?.isActive !== false;

export const openScreen = (options: ScreenOptions): Screen => {
  const { el, xterm, host, onInput, onSize, onFont } = options;
  /** The press that is going on was on a link that somebody made or a web page. */
  let followed = false;
  /** Whoever marks a part of a link does not mean to go there. */
  const follow = (link: string): void => {
    if (terminal.getSelection() !== '') return;
    followed = true;
    host.visit(link);
  };
  const terminal: Terminal = new xterm.Terminal({
    allowProposedApi: true,
    cursorBlink: false,
    cursorInactiveStyle: 'outline',
    fontFamily: host.font,
    fontSize: fontFor(0, ADVANCE, host.hand),
    lineHeight: 1.2,
    linkHandler: { activate: (_event, link) => follow(link) },
    minimumContrastRatio: CONTRAST,
    scrollback: SCROLLBACK,
    theme: host.theme(),
  });
  const fitting = new xterm.FitAddon();
  terminal.loadAddon(fitting);
  terminal.loadAddon(new xterm.Unicode11Addon());
  terminal.unicode.activeVersion = '11';
  terminal.loadAddon(new xterm.WebLinksAddon((_event, link) => follow(link)));
  withSheets(host.page, () => terminal.open(el));
  terminal.textarea?.setAttribute('autocomplete', 'off');

  const undo: (() => void)[] = [];
  const on = <K extends keyof HTMLElementEventMap>(
    type: K,
    listener: (event: HTMLElementEventMap[K]) => void,
    settings: AddEventListenerOptions = {},
  ): void => {
    el.addEventListener(type, listener, settings);
    undo.push(() => el.removeEventListener(type, listener, settings));
  };

  const copySelection = (): void => {
    const text = terminal.getSelection();
    if (text !== '') host.copy(text);
  };

  const drawnIn = (): HTMLElement => el.querySelector<HTMLElement>('.xterm-screen') ?? el;
  let card: { dispose(): void } | null = null;
  const drawing = (): Card | null => {
    if (card === null) return null;
    // Beside it is one for the line under a link, which has a class.
    const canvas = drawnIn().querySelector<HTMLCanvasElement>('canvas:not([class])');
    const ratio = host.page.defaultView?.devicePixelRatio ?? 1;
    return canvas === null ? null : { ratio, height: canvas.height };
  };
  const ahead = lettersAhead(terminal, host.page, drawnIn, host.now, host.later, drawing);
  terminal.onData((text) => {
    ahead.typed(text);
    onInput(text);
  });
  // Somebody scrolls: they stay with their line.
  terminal.onRender(() => ahead.moved());
  terminal.onBinary(onInput);
  terminal.parser.registerOscHandler(52, (data) => {
    const text = copied(data);
    if (text !== null && justActed()) host.copy(text);
    return true;
  });
  terminal.attachCustomKeyEventHandler((event) => {
    const answer = answerTo(event, host.mac);
    if (answer === 'shell') return true;
    if (answer === 'page') return false;
    // Both halves of the key are stopped, the work is done once.
    event.preventDefault();
    if (event.type !== 'keydown') return false;
    if (answer === 'copy') copySelection();
    else terminal.input(answer.send);
    return false;
  });

  const paste = (text: string): void => terminal.paste(pasted(text));
  // By a key or a menu. Before xterm hears of it: that hands on whatever is in it.
  on(
    'paste',
    (event) => {
      event.preventDefault();
      event.stopPropagation();
      paste(event.clipboardData?.getData('text/plain') ?? '');
    },
    { capture: true },
  );

  // Copied on select. After xterm's own `mouseup`, and in the event: a browser copies only there.
  on('mousedown', () => {
    host.page.defaultView?.addEventListener('mouseup', copySelection, { once: true });
  });
  undo.push(() => host.page.defaultView?.removeEventListener('mouseup', copySelection));

  const cellAt = (finger: Finger): Cell => {
    const box = drawnIn().getBoundingClientRect();
    const within = (value: number, size: number, count: number): number =>
      Math.min(count - 1, Math.max(0, Math.floor((value / Math.max(1, size)) * count)));
    return {
      col: within(finger.x - box.left, box.width, terminal.cols),
      row: within(finger.y - box.top, box.height, terminal.rows) + terminal.buffer.active.viewportY,
    };
  };

  let links: PathLinks | undefined;
  /** The paths in the text can be pressed from here on. */
  const withPaths = (at: Finger): PathLinks => {
    const { paths, later, now } = host;
    // A finger points at nothing: under it a path is found when it is pressed.
    const pointer = host.hand ? undefined : at;
    links ??= pathLinks({ terminal, drawnIn, pointer, host: paths, later, now });
    return links;
  };
  const fingerOf = ({ clientX: x, clientY: y }: MouseEvent): Finger => ({ x, y });
  if (!host.hand) {
    const moved = (event: MouseEvent): void => {
      withPaths(fingerOf(event));
    };
    on('mousemove', moved, { once: true });
  }
  let pressed: Cell | undefined;
  /** Calls off the press that may be the first of two. */
  let callOff = (): void => {};
  on('mousedown', (event) => {
    callOff();
    followed = false;
    pressed = cellAt(fingerOf(event));
  });
  // By the rule for every link here: where it is pressed it is let go, and nothing got selected.
  on('mouseup', (event) => {
    const cell = cellAt(fingerOf(event));
    const isPress = event.button === 0 && cell.col === pressed?.col && cell.row === pressed.row;
    pressed = undefined;
    if (!isPress || followed || terminal.getSelection() !== '') return;
    // It is for the program that has the mouse; with Shift held xterm keeps it from it as well.
    if (terminal.modes.mouseTrackingMode !== 'none' && !event.shiftKey) return;
    // Read now, opened later: until then a program may draw something else there.
    const path = withPaths(fingerOf(event)).press(cell);
    callOff = host.later(() => void path.then((open) => open?.()), TWICE_MS);
  });
  const lineHeight = (): number => drawnIn().getBoundingClientRect().height / terminal.rows;

  let under: Finger = { x: 0, y: 0 };
  const turnWheel = (by: number): void => {
    const wheel = new WheelEvent('wheel', {
      deltaY: by,
      deltaMode: WheelEvent.DOM_DELTA_LINE,
      clientX: under.x,
      clientY: under.y,
      bubbles: true,
      cancelable: true,
    });
    drawnIn().dispatchEvent(wheel);
  };

  let rest = 0;
  const scroll = (pixels: number): void => {
    const line = lineHeight();
    if (line <= 0) return;
    rest += pixels / line;
    const lines = Math.trunc(rest);
    rest -= lines;
    if (lines === 0) return;
    const own =
      terminal.buffer.active.type === 'normal' && terminal.modes.mouseTrackingMode === 'none';
    if (own) {
      terminal.scrollLines(lines);
      return;
    }
    // vim, less, htop scroll themselves: xterm tells them of a wheel, one event a line.
    for (let line = 0; line < Math.abs(lines); line += 1) turnWheel(Math.sign(lines));
  };

  let halt = (): void => {};
  let word: Span | null = null;
  let base = terminal.options.fontSize ?? 0;
  const mark = (span: Span): void => terminal.select(span.col, span.row, span.length);
  const actions: TouchActions = {
    scroll,
    swing(speed) {
      let left = speed;
      halt = host.frames((ms) => {
        const step = swung(left, ms);
        left = step.speed;
        scroll(step.pixels);
        if (left === 0) halt();
      });
    },
    still() {
      halt();
      rest = 0;
      base = terminal.options.fontSize ?? base;
    },
    hold(at) {
      const cell = cellAt(at);
      const text = terminal.buffer.active.getLine(cell.row)?.translateToString() ?? '';
      word = wordAt(text, cell.col, cell.row);
      mark(word);
    },
    extend(to) {
      if (word !== null) mark(spanTo(word, cellAt(to), terminal.cols));
    },
    held: copySelection,
    pinch(scale) {
      const size = pinched(base, scale);
      if (size === terminal.options.fontSize) return;
      onFont(size);
    },
    pinched: () => {},
  };
  const touch = touching(actions, host.later);
  const fingers = (event: TouchEvent): readonly Finger[] =>
    Array.from(event.touches, (each) => ({ x: each.clientX, y: each.clientY }));
  on(
    'touchstart',
    (event) => {
      under = fingers(event)[0] ?? under;
      touch.start(fingers(event), event.timeStamp);
    },
    { passive: true },
  );
  on('touchmove', (event) => {
    if (touch.move(fingers(event), event.timeStamp) && event.cancelable) event.preventDefault();
  });
  on('touchend', (event) => {
    // A tap goes on as a click: it focuses, it follows a link.
    if (touch.end(event.touches.length, event.timeStamp) && event.cancelable)
      event.preventDefault();
  });
  on('touchcancel', () => touch.cancel());
  // Held with a finger the browser would open its menu over the selection.
  if (host.hand) on('contextmenu', (event) => event.preventDefault());

  const plain = (): void => {
    const was = card;
    card = null;
    // xterm goes back to its own renderer, which writes its styles anew.
    if (was !== null) withSheets(host.page, () => was.dispose());
  };
  const show = (shown: boolean): void => {
    if (!shown) {
      plain();
      return;
    }
    if (card !== null) return;
    try {
      const drawn = new xterm.WebglAddon();
      drawn.onContextLoss(plain);
      terminal.loadAddon(drawn);
      card = drawn;
    } catch {
      // No graphics card for this page: xterm's own renderer stays, slower and as right.
      card = null;
    }
  };

  let told: Size | null = null;
  return {
    write: (bytes, drawn) =>
      terminal.write(bytes, () => {
        ahead.drawn();
        drawn();
      }),
    wipe: () => {
      ahead.forget();
      terminal.write('\x1bc');
    },
    fit(font) {
      if (el.clientWidth === 0 || el.clientHeight === 0) return;
      const size = font ?? fontFor(el.clientWidth, ADVANCE, host.hand);
      if (terminal.options.fontSize !== size) terminal.options.fontSize = size;
      const room = fitting.proposeDimensions();
      if (room === undefined || !(room.cols > 1) || !(room.rows > 1)) return;
      if (terminal.cols !== room.cols || terminal.rows !== room.rows) {
        terminal.resize(room.cols, room.rows);
        ahead.forget();
      }
      if (told?.cols === room.cols && told.rows === room.rows) return;
      told = { cols: room.cols, rows: room.rows };
      onSize(told);
    },
    show,
    restyle: () => {
      terminal.options.theme = host.theme();
    },
    focus: () => terminal.focus(),
    press: (key, ctrl) =>
      terminal.input(barKey(key, ctrl, terminal.modes.applicationCursorKeysMode)),
    type: (text) => terminal.input(text),
    paste,
    cut: () => ahead.forget(),
    dispose() {
      callOff();
      links?.dispose();
      halt();
      ahead.forget();
      touch.cancel();
      for (const each of undo) each();
      plain();
      terminal.dispose();
    },
  };
};
