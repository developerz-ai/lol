// A keyboard over a terminal: nearly everything is the shell's. What is not, and what a terminal
// program on the desktop does with a key that the browser's does not, is here.

export interface KeyPress {
  readonly key: string;
  readonly ctrlKey: boolean;
  readonly shiftKey: boolean;
  readonly altKey: boolean;
  readonly metaKey: boolean;
}

export type KeyAnswer =
  | 'shell'
  /** Left alone: the page or the browser has a use for it. */
  | 'page'
  | 'copy'
  | { readonly send: string };

const SHELL: KeyAnswer = 'shell';
const PAGE: KeyAnswer = 'page';

/** What the command key does in every text field of a Mac, in the shell's words. */
const MAC_EDITS: Readonly<Record<string, string>> = {
  arrowleft: '\x01',
  arrowright: '\x05',
  backspace: '\x15',
};

export const answerTo = (press: KeyPress, mac: boolean): KeyAnswer => {
  const key = press.key.toLowerCase();
  // A line more, not the end of it: lol's prompt takes Ctrl-J for that, a shell does not mind.
  if (key === 'enter' && press.shiftKey && !press.ctrlKey && !press.altKey && !press.metaKey) {
    return { send: '\n' };
  }
  if (press.altKey) return SHELL;
  if (mac && press.metaKey) {
    const edit = MAC_EDITS[key];
    if (edit !== undefined && !press.ctrlKey) return { send: edit };
    return key === 'c' ? 'copy' : PAGE;
  }
  if (press.metaKey) return PAGE;
  if (!press.ctrlKey) return SHELL;
  if (press.shiftKey) return key === 'c' ? 'copy' : key === 'v' ? PAGE : SHELL;
  // Pasting, and the size of the page: the browser does it when nobody stops it.
  if (!mac && (key === 'v' || key === 'k')) return PAGE;
  if (!mac && (key === '-' || key === '=' || key === '+' || key === '0')) return PAGE;
  return SHELL;
};
