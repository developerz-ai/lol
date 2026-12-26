// One terminal of the page on one session. The store keeps it through a lost relay; this adds what
// a person sees of that: the old screen stays until the new one is here, a server that went away
// is waited for, a shell somebody left is over at once, and one that broke says so.
import type { Problem } from '@web/protocol';
import type { TermHandle, TermSink } from '../store/types';

export type AttachState =
  | { readonly at: 'opening' }
  | { readonly at: 'live' }
  /** The way to the server is broken; it comes back by itself. */
  | { readonly at: 'lost' }
  /** The shell broke, or could not be opened. `code`: what it ended with. */
  | { readonly at: 'ended'; readonly why: Problem | null; readonly code: number | null }
  /** Somebody left it, here or elsewhere: nothing to read, nothing to do. */
  | { readonly at: 'left' };

export interface Size {
  readonly cols: number;
  readonly rows: number;
}

/** The part of the screen this needs. */
export interface Paper {
  /** `drawn` is called once they are on the screen. */
  write(bytes: Uint8Array, drawn: () => void): void;
  /** Empties screen and scrollback, in order with what was written. */
  wipe(): void;
}

export interface AttachOptions {
  readonly open: (size: Size, sink: TermSink) => TermHandle;
  readonly paper: Paper;
  readonly onState: (state: AttachState) => void;
  /** Calls `fn` after `ms`; gives back what calls it off. */
  readonly later: (fn: () => void, ms: number) => () => void;
}

export interface Attached {
  /** The first call opens it. */
  size(size: Size): void;
  /** The same size again: of two pages on one shell the one that spoke last decides it. */
  claim(): void;
  /** Somebody touched a key or the screen: after a pause that claims the size too. */
  here(): void;
  type(text: string): void;
  /** Whether relay and server can be reached. */
  way(open: boolean): void;
  /** Opens it anew after it ended, or now in place of after the pause. */
  again(): void;
  dispose(): void;
}

/** The server went away under the terminal and its state has not said so yet. */
const RETRY_MS = 2000;
/** Long enough to have been at another device. */
const PAUSE_MS = 5000;
/** A shell that ends this soon after Enter or Ctrl-D was told to, whatever its code is. */
const TOLD_MS = 3000;
const tells = (text: string): boolean => ['\r', '\n', '\x04'].includes(text.at(-1) ?? '');
/** SIGKILL. On a small machine it is mostly the kernel, out of memory. */
export const KILLED = 137;
/** A line that leaves a shell, and is nothing else. */
const leaves = (line: string): boolean =>
  line.endsWith('\x04') || /(?:^|[\r\n]) ?(?:exit|logout)(?: \d{1,3})? ?[\r\n]$/.test(line);
/** So much of a line is kept: more than the longest that leaves, so none is taken for its end. */
const LINE = 16;

export const attach = ({ open, paper, onState, later }: AttachOptions): Attached => {
  let size: Size | null = null;
  let handle: TermHandle | null = null;
  let way = true;
  let ended = false;
  let written = false;
  let fresh = false;
  /** Counts terminals: what an older one still says is let go. */
  let turn = 0;
  let callOff = (): void => {};
  let paused = true;
  let unpause = (): void => {};
  /** Typed before it was there for the first time. Later it is not kept: another screen is there. */
  let early = '';
  let live = false;
  let told = false;
  /** The last line that was typed, up to its Enter. */
  let line = '';
  let untell = (): void => {};

  const claim = (): void => {
    if (size !== null) handle?.size(size.cols, size.rows);
  };

  const type = (text: string): void => {
    if (!live) {
      if (!written && !ended && way) early += text;
      return;
    }
    untell();
    line = `${tells(line) ? '' : line}${text}`.slice(-LINE);
    told = tells(text);
    if (told) {
      untell = later(() => {
        told = false;
      }, TOLD_MS);
    }
    handle?.write(text);
  };

  /** What was typed early, once it can be. */
  const hand = (): void => {
    if (handle === null || early === '') return;
    const text = early;
    early = '';
    type(text);
  };

  const over = (why: Problem | undefined, code: number | undefined): void => {
    ended = true;
    early = '';
    // The code of a shell is that of its last command: after `exit` it is nobody's failure. Not so
    // when a command was sent and the shell itself was killed: that is news.
    const meant = told && (code !== KILLED || leaves(line));
    if (why === undefined && (code === undefined || code === 0 || meant)) onState({ at: 'left' });
    else onState({ at: 'ended', why: why ?? null, code: code ?? null });
  };

  const start = (): void => {
    callOff();
    if (size === null || handle !== null || ended || !way) return;
    turn += 1;
    const mine = turn;
    onState({ at: 'opening' });
    const opened = open(size, {
      open() {
        if (mine !== turn) return;
        fresh = written;
        live = true;
        onState({ at: 'live' });
        hand();
      },
      data(bytes, drawn) {
        if (mine !== turn) return;
        if (fresh) paper.wipe();
        fresh = false;
        written = true;
        paper.write(bytes, drawn);
      },
      end(why, code) {
        if (mine !== turn) return;
        turn += 1;
        handle = null;
        live = false;
        if (why?.code === 'offline') {
          onState({ at: 'lost' });
          callOff = later(start, RETRY_MS);
        } else over(why, code);
      },
    });
    // A refusal may have come before the handle did.
    if (mine !== turn) return;
    handle = opened;
    // Nor does it have to wait: opened at once, there was nothing yet to type into.
    if (live) hand();
  };

  return {
    size(next) {
      if (size !== null && size.cols === next.cols && size.rows === next.rows) return;
      size = next;
      if (handle === null) start();
      else handle.size(next.cols, next.rows);
    },
    claim,
    here() {
      if (paused) claim();
      paused = false;
      unpause();
      unpause = later(() => {
        paused = true;
      }, PAUSE_MS);
    },
    type,
    way(now) {
      if (now === way) return;
      way = now;
      if (ended) return;
      if (!now) {
        live = false;
        early = '';
        onState({ at: 'lost' });
      } else if (handle === null) start();
    },
    again() {
      ended = false;
      start();
    },
    dispose() {
      turn += 1;
      ended = true;
      callOff();
      unpause();
      untell();
      handle?.close();
      handle = null;
    },
  };
};
