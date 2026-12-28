// A terminal that is open: its screen, the element that is drawn in, and what it is attached to.
// It belongs to no page: whoever shows it hears of it, and hands it on when they go.
import type { TermHandle, TermSink } from '../store/types';
import { type Attached, type AttachState, attach, type Size } from './attach';
import { browserHost, later } from './browser-host';
import type { PathHost } from './path-links';
import { openScreen, type Screen, type Xterm } from './screen';

/** Who shows it now, or keeps it while nobody does. */
export interface Owner {
  readonly became: (state: AttachState) => void;
  /** Typed, pasted, or answered to a program. */
  readonly typed: (text: string) => void;
  /** A size of the letters was chosen with two fingers. */
  readonly font: (size: number) => void;
  readonly copy: (text: string) => void;
  readonly visit: (link: string) => void;
  readonly paths: PathHost;
}

export interface LiveTerminal {
  readonly el: HTMLElement;
  readonly paper: Screen;
  readonly attached: Attached;
  state(): AttachState;
  give(owner: Owner): void;
  dispose(): void;
}

export interface LiveInput {
  readonly el: HTMLElement;
  readonly xterm: Xterm;
  readonly open: (size: Size, sink: TermSink) => TermHandle;
  readonly owner: Owner;
}

export const openLive = ({ el, xterm, open, owner: first }: LiveInput): LiveTerminal => {
  let owner = first;
  let state: AttachState = { at: 'opening' };
  const attached = attach({
    open,
    paper: { write: (bytes, drawn) => paper.write(bytes, drawn), wipe: () => paper.wipe() },
    onState: (next) => {
      state = next;
      if (next.at !== 'live') paper.cut();
      owner.became(next);
    },
    later,
  });
  const paper = openScreen({
    el,
    xterm,
    host: browserHost(el, {
      copy: (text) => owner.copy(text),
      visit: (link) => owner.visit(link),
      paths: {
        dirs: () => owner.paths.dirs(),
        find: (dirs, paths) => owner.paths.find(dirs, paths),
        open: (found, line) => owner.paths.open(found, line),
      },
    }),
    onInput: (text) => owner.typed(text),
    onSize: (size) => attached.size(size),
    onFont: (size) => owner.font(size),
  });
  return {
    el,
    paper,
    attached,
    state: () => state,
    give: (next) => {
      owner = next;
    },
    dispose: () => {
      attached.dispose();
      paper.dispose();
    },
  };
};
