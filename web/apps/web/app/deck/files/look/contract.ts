// What the files window and the viewers say to each other. They are two builds, and a tab that has
// been open since the last release meets the viewers of this one: so it is small, and only grows.
import type { FilePart, Problem } from '@web/protocol';

/** A part of a file, or why there is none. An error class of one build means nothing to the other. */
export type PartOrWhy = FilePart | { readonly why: Problem };

export interface LookProps {
  /** Absolute, on the server. */
  readonly path: string;
  /** In the head of the window: the buttons of a viewer go there. */
  readonly tools: HTMLElement;
  readonly read: (
    path: string,
    part: { readonly at: number; readonly length: number; readonly stamp?: string },
  ) => Promise<PartOrWhy>;
  /** Shows another file of the server, at this line of it: a link in this one leads there. */
  readonly go: (path: string, line?: number) => void;
  /** It is text, whatever its name says, and nothing here draws it. */
  readonly onText?: (() => void) | undefined;
  /** Takes the keys at once: somebody asked for this very file. */
  readonly focus?: boolean | undefined;
}

export interface LookIsland {
  mount(el: HTMLElement, props: LookProps): () => void;
}
