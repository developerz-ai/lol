// A terminal on one of our sessions, in tmux's control mode (`tmux -C attach-session`): the output
// of the pane as the program wrote it, so that the browser's terminal is the program's terminal.
// A plain attach would not do: tmux draws what is seen last, and lines that go by in a burst never
// reach the scrollback of the browser.
//
// Pure: bytes from tmux go in, bytes for the terminal and command lines for tmux come out.
//
// tmux runs one line of commands without reading the pane in between. So history, screen, cursor
// and modes asked for in one line are one moment: what was said before is in the answer, what is
// said after it goes through. Nothing is lost and nothing comes twice.
//
// Needs tmux 3.1 (`capture-pane -N`); before 3.2 it does not know `pause-after` and goes on
// without it.
import type { Problem } from '@web/protocol';
import type { TermEnd } from '../port';
import { rest } from './rest';

export interface ControlOptions {
  /** The name of the session, as it is. */
  readonly session: string;
  readonly cols: number;
  readonly rows: number;
  /** One line of commands, with its end. */
  readonly send: (line: string) => void;
  /** For the terminal in the browser. */
  readonly data: (bytes: Uint8Array) => void;
  /** Input goes to tmux, */
  readonly asked: () => void;
  /** and all that `data` was told until now is from before tmux took it. */
  readonly answered: () => void;
  /** Once: what ran there ended, with its code, or `why` not. */
  readonly end: (how: TermEnd) => void;
}

export interface Control {
  /**
   * Asks for the screen, once `send` leads somewhere. tmux reads that after it has attached, and
   * waiting for its word would be one more way to the server and back.
   */
  begin(): void;
  /** What tmux writes, cut anywhere. */
  feed(chunk: Uint8Array): void;
  /** What was typed or pasted. */
  write(bytes: Uint8Array): void;
  /** Also when it has that size: of two pages on one session the one that spoke last decides. */
  resize(cols: number, rows: number): void;
  /** The page lags. Nothing is told until `resume`, and what was missed is not told either. */
  pause(): void;
  /** Shows the screen as it is by now. */
  resume(): void;
}

/** Lines of history at the start. A phone takes that in a moment; the rest is in tmux. */
const HISTORY = 5000;
/** The same for a page that lagged: its line is slow, and more would make it lag again. */
const CATCH_UP = 1000;
/** Bytes of input in one command line. */
const KEYS = 512;
/**
 * Bytes kept for one terminal, all together: the answers for a screen until the last of them is
 * there, one without its end, a line without its end, input for a pane nobody has named. 5000 lines of history in colours are a third of it; a server that sends without
 * end must not take the memory of all who use this relay.
 */
export const MOST = 4 * 1024 * 1024;
/** What a line costs to keep besides its bytes. */
const LINE = 128;
const NO_TERMINAL: Problem = {
  code: 'no_terminal',
  message: 'What the server sent is no terminal, or too much for one. It was closed.',
  fix: 'Open it again. If this comes back, look at what runs on that server.',
};
const PANE = /^%\d+$/;

/** Seconds the page may lag before tmux stops keeping output for it. */
const LAG = 5;

const FORMAT = [
  'pane_id',
  'history_size',
  'alternate_on',
  'cursor_x',
  'cursor_y',
  'scroll_region_upper',
  'scroll_region_lower',
  'pane_height',
  'cursor_flag',
  'keypad_cursor_flag',
  'keypad_flag',
  'insert_flag',
  'origin_flag',
  'wrap_flag',
  'mouse_standard_flag',
  'mouse_button_flag',
  'mouse_all_flag',
  'mouse_sgr_flag',
] as const;
type Field = (typeof FORMAT)[number];

type Lines = readonly Uint8Array[];
type Answer = (lines: Lines, refused: boolean) => void;

const NEWLINE = 0x0a;
const PERCENT = 0x25;
const ESCAPE = 0x1b;
const BACKSLASH = 0x5c;
const ZERO = 0x30;
const encoder = new TextEncoder();
const decoder = new TextDecoder();

/**
 * What the browser's terminal answers to a question of the program (what are you, where is the
 * cursor). tmux has answered it already: a second answer would stand on the prompt as text.
 */
// biome-ignore lint/suspicious/noControlCharactersInRegex: escape sequences are what it reads
const ANSWER = /^\x1b\[(?:\?[\d;]*c|>[\d;]*c|0n|\??\d+;\d+R)$/;
// biome-ignore lint/suspicious/noControlCharactersInRegex: the marks around a paste
const PASTE = /^\x1b\[200~([\s\S]*)\x1b\[201~$/;

/** Control mode writes `\` and everything below a space as `\ooo`. */
export const unescaped = (bytes: Uint8Array): Uint8Array => {
  if (!bytes.includes(BACKSLASH)) return bytes;
  const out = new Uint8Array(bytes.length);
  const digit = (at: number): number => (bytes[at] ?? ZERO) - ZERO;
  let to = 0;
  for (let at = 0; at < bytes.length; at += 1) {
    const byte = bytes[at] ?? 0;
    if (byte === BACKSLASH) {
      out[to] = (digit(at + 1) << 6) | (digit(at + 2) << 3) | digit(at + 3);
      at += 3;
    } else out[to] = byte;
    to += 1;
  }
  return out.subarray(0, to);
};

/** `=`: this name and no other that begins with it. In quotes as a shell has them. */
const exactly = (session: string, rest: string): string =>
  `'=${session.replaceAll("'", "'\\''")}${rest}'`;

const joined = (parts: readonly Uint8Array[]): Uint8Array => {
  const whole = new Uint8Array(parts.reduce((sum, part) => sum + part.length, 0));
  let at = 0;
  for (const part of parts) {
    whole.set(part, at);
    at += part.length;
  }
  return whole;
};

/** The screen of a pane as what a terminal has to be told to show it. */
const painted = (
  state: ReadonlyMap<Field, string>,
  history: Lines,
  saved: Lines,
  screen: Lines,
): Uint8Array => {
  const on = (field: Field): boolean => state.get(field) === '1';
  const number = (field: Field): number => Number(state.get(field) ?? 0);
  const parts: Uint8Array[] = [];
  const add = (text: string): void => void parts.push(encoder.encode(text));
  const lines = (some: Lines, after: string): void =>
    some.forEach((line, at) => {
      parts.push(line);
      add(at + 1 < some.length ? '\r\n' : after);
    });

  // A pane without history answers with its first line instead of with nothing.
  if (number('history_size') > 0) lines(history, '\r\n');
  if (on('alternate_on')) {
    lines(saved, '');
    add('\x1b[m\x1b[?1049h\x1b[H');
  }
  lines(screen, '\x1b[m');
  const upper = number('scroll_region_upper');
  const lower = number('scroll_region_lower');
  if (upper > 0 || lower + 1 < number('pane_height')) add(`\x1b[${upper + 1};${lower + 1}r`);
  // Before the origin: from then on places count from the region's top.
  add(`\x1b[${number('cursor_y') + 1};${number('cursor_x') + 1}H`);
  if (on('origin_flag')) {
    add(`\x1b[?6h\x1b[${number('cursor_y') - upper + 1};${number('cursor_x') + 1}H`);
  }
  if (on('keypad_cursor_flag')) add('\x1b[?1h');
  if (on('keypad_flag')) add('\x1b=');
  if (on('insert_flag')) add('\x1b[4h');
  if (!on('wrap_flag')) add('\x1b[?7l');
  if (on('mouse_standard_flag')) add('\x1b[?1000h');
  if (on('mouse_button_flag')) add('\x1b[?1002h');
  if (on('mouse_all_flag')) add('\x1b[?1003h');
  if (on('mouse_sgr_flag')) add('\x1b[?1006h');
  if (!on('cursor_flag')) add('\x1b[?25l');
  // Whether the program wants its pastes marked tmux does not tell. So the browser marks them all,
  // and `paste-buffer -p` leaves the marks on where they are wanted.
  add('\x1b[?2004h');
  return joined(parts);
};

export const control = (options: ControlOptions): Control => {
  const { session, send, data } = options;
  const left = rest();
  /** Who waits for the answers, in their order. The first is the one to `attach-session`. */
  const waiting: Answer[] = [];
  let block: { readonly tail: string; readonly lines: Uint8Array[]; size: number } | null = null;
  let pane = '';
  /** Between the screen and its end: output goes through. */
  let live = false;
  /** The screen is asked for and not yet here. */
  let painting = false;
  /** The page takes nothing now. */
  let held = false;
  let ended = false;
  /** Input before the pane was known. */
  const typed: Uint8Array[] = [];
  let typedSize = 0;
  /** The answers for the screen that is asked for. */
  let screenSize = 0;

  const check = (): void => {
    const size = screenSize + (block?.size ?? 0) + left.size + typedSize;
    if (size > MOST) over({ why: NO_TERMINAL });
  };

  /** `answers`: one for each command of the line. */
  const ask = (line: string, ...answers: readonly Answer[]): void => {
    waiting.push(...answers);
    send(`${line}\n`);
  };
  const ignore: Answer = () => undefined;

  const claim = (cols: number, rows: number): void => {
    // To where it is already: that makes it the latest client, the one whose size counts.
    ask(`switch-client -t ${exactly(session, '')}`, ignore);
    ask(`refresh-client -C ${cols},${rows}`, ignore);
  };

  /** tmux keeps the pane's output to itself; what it sent already is let go. */
  const hush = (): void => {
    live = false;
    ask(`refresh-client -A '${pane}:pause'`, ignore);
  };

  /** `anew`: over an old screen, for which the pane was paused. */
  const paint = (anew: boolean): void => {
    painting = true;
    const back = anew ? CATCH_UP : HISTORY;
    let state: ReadonlyMap<Field, string> = new Map();
    let history: Lines = [];
    let saved: Lines = [];
    const what = pane === '' ? exactly(session, ':') : `'${pane}'`;
    ask(
      [
        ...(anew ? [`refresh-client -A '${pane}:continue'`] : []),
        `display-message -p -t ${what} "${FORMAT.map((field) => `#{${field}}`).join(' ')}"`,
        // Joined where they were wrapped: a narrower screen wraps them anew.
        `capture-pane -p -e -J -t ${what} -S -${back} -E -1`,
        `capture-pane -p -e -N -a -q -t ${what}`,
        `capture-pane -p -e -N -t ${what}`,
      ].join(' ; '),
      ...(anew ? [ignore] : []),
      ([line], refused) => {
        // The rest of the line is not run then.
        if (refused) return over({});
        const values = decoder.decode(line).split(' ');
        state = new Map(FORMAT.map((field, at) => [field, values[at] ?? '']));
        pane = state.get('pane_id') ?? '';
        // It goes into commands.
        if (!PANE.test(pane)) return over({ why: NO_TERMINAL });
        typedSize = 0;
        for (const bytes of typed.splice(0)) input(bytes);
      },
      (lines) => {
        history = lines;
      },
      (lines) => {
        saved = lines;
      },
      (lines) => {
        painting = false;
        screenSize = 0;
        if (held) return hush();
        live = true;
        const clear = encoder.encode(anew ? '\x1bc' : '');
        data(joined([clear, painted(state, history, saved, lines)]));
      },
    );
  };

  const put = (command: string): void => {
    options.asked();
    ask(command, options.answered);
  };

  function input(bytes: Uint8Array): void {
    const text = bytes[0] === ESCAPE ? decoder.decode(bytes) : '';
    if (ANSWER.test(text)) return;
    const pasted = PASTE.exec(text)?.[1];
    if (pasted === undefined) {
      for (let at = 0; at < bytes.length; at += KEYS) {
        const keys = Array.from(bytes.subarray(at, at + KEYS), (byte) => byte.toString(16));
        put(`send-keys -t '${pane}' -H ${keys.join(' ')}`);
      }
      return;
    }
    const all = encoder.encode(pasted);
    // In pieces: `-a` adds to the buffer.
    for (let at = 0; at < all.length; at += KEYS) {
      const octal = Array.from(
        all.subarray(at, at + KEYS),
        (byte) => `\\${byte.toString(8).padStart(3, '0')}`,
      );
      ask(`set-buffer ${at === 0 ? '' : '-a '}-b lol-web "${octal.join('')}"`, ignore);
    }
    // `-r`: the browser has made its line ends what Enter sends.
    if (all.length > 0) put(`paste-buffer -b lol-web -t '${pane}' -p -r -d`);
  }

  function over(how: TermEnd): void {
    if (ended) return;
    ended = true;
    block = null;
    left.take();
    typed.length = 0;
    // Who waits holds the answers before its own.
    waiting.length = 0;
    options.end(how);
  }

  const notice = (head: readonly string[], line: Uint8Array): void => {
    const [name, about] = head;
    if (name === '%begin') block = { tail: head.slice(1).join(' '), lines: [], size: 0 };
    // Not tmux's own: see OURS in open.ts.
    else if (name === '%code') over({ code: Number(about) || 0 });
    else if (!live || about !== pane) return;
    else if (name === '%output') {
      data(unescaped(line.subarray('%output '.length + pane.length + 1)));
    } else if (name === '%extended-output') {
      // `%extended-output %0 12 : …`, with room for more before the colon.
      const colon = line.indexOf(0x3a);
      data(unescaped(line.subarray(colon + 2)));
    } else if (name === '%pause') {
      live = false;
      paint(true);
    }
  };

  const take = (line: Uint8Array): void => {
    const text = line[0] === PERCENT ? decoder.decode(line.subarray(0, 64)) : '';
    if (block === null) {
      if (text !== '') notice(text.split(' '), line);
      return;
    }
    // An answer can be a file with such lines in it. Its end has time, number and flags of its
    // beginning, and nothing after them.
    const refused = text === `%error ${block.tail}`;
    if (!refused && text !== `%end ${block.tail}`) {
      block.lines.push(line.slice());
      block.size += line.length + LINE;
      check();
      return;
    }
    const { lines, size } = block;
    if (painting) screenSize += size;
    block = null;
    waiting.shift()?.(lines, refused);
  };

  return {
    begin() {
      waiting.push(ignore);
      claim(options.cols, options.rows);
      ask(`refresh-client -f pause-after=${LAG}`, ignore);
      paint(false);
    },
    feed(chunk) {
      let from = 0;
      for (let at = chunk.indexOf(NEWLINE); at >= 0 && !ended; at = chunk.indexOf(NEWLINE, from)) {
        const piece = chunk.subarray(from, at);
        from = at + 1;
        if (left.size === 0) take(piece);
        else {
          left.add(piece);
          take(left.take());
        }
      }
      if (ended || from === chunk.length) return;
      left.add(chunk.subarray(from));
      check();
    },
    write(bytes) {
      // Also while the screen is taken anew: on a slow line that is behind all that floods it, and
      // what stops the flood is typed here.
      if (ended) return;
      if (pane !== '') return input(bytes);
      typed.push(bytes);
      typedSize += bytes.length + LINE;
      check();
    },
    resize: claim,
    pause() {
      held = true;
      if (live) hush();
    },
    resume() {
      held = false;
      if (!live && !painting && pane !== '' && !ended) paint(true);
    },
  };
};
