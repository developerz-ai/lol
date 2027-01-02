// What a viewer is: it gets a place to draw in and a file, and gives back what one can do with it.
// The frame around it (`look.tsx`) has the buttons, the keys and the words when something is wrong.
import type { IconGlyph } from '@ultimat3/ui';
import type { LookTranslator } from './say';
import type { Progress, Source } from './source';
import type { Still } from './still';

export interface Stage {
  /** Empty. What is put into it is taken out by the frame. */
  readonly el: HTMLElement;
  readonly source: Source;
  /** It was closed while the viewer was still at work. */
  readonly signal: AbortSignal;
  /** For whatever a viewer waits for before it begins something. */
  readonly still: Still;
  readonly t: LookTranslator;
  /** As text it is too large for the relay, which says so in these words. */
  readonly tooLarge?: string | undefined;
  /** 0.5 as `50%`. */
  readonly percent: (share: number) => string;
  /** How much of the file is there, while it loads. */
  readonly progress: Progress;
  /** What stands beside its name: `1280 × 720`. */
  facts(words: string): void;
  /** Something went wrong after it was shown. */
  fail(error: unknown): void;
  /** A link was pressed: nothing opens before somebody has read where it leads. */
  link(address: string): void;
  /** Another file of the server, which takes the place of this one. */
  go(path: string, line?: number | undefined): void;
}

export interface Zoom {
  larger(): void;
  smaller(): void;
  /** As it was at first: all of it in sight. */
  fit(): void;
  /** `100 %`; read again after each of these and after `changed`. */
  value(): string;
}

export interface Tool {
  readonly icon: IconGlyph;
  readonly label: string;
  readonly press: () => void;
  readonly pressed?: boolean;
}

export interface Shown {
  readonly zoom?: Zoom;
  readonly tools?: readonly Tool[];
  /** What scrolls: the keys that scroll a page do it, wherever the focus is. */
  readonly scroller?: HTMLElement;
  /** An arrow key: `x` and `y` are -1, 0 or 1. */
  readonly move?: (x: number, y: number) => void;
  /** The space bar, and Enter. */
  readonly press?: () => void;
  /** Gives back what it holds: workers, addresses of blobs, the graphics card. */
  dispose(): void;
}

export interface Hooks {
  /** The zoom is another one by a wheel or by fingers. */
  changed(): void;
  /**
   * The file is another one since it was read, and so everything that was: it is read from its
   * beginning and drawn anew. `open` is the name of what was open in it, for the viewer that comes.
   */
  anew(open: string): void;
  /** What was open in it before that, if it is still there. */
  readonly open?: string | undefined;
}

export type Viewer = (stage: Stage, hooks: Hooks) => Promise<Shown>;
