// Where in the text of a file somebody is: at a line they asked for, at its start or its end, or where
// they have scrolled to. The text may come only later, or once more, and of a large file another part.
import { createSignal, flush, onCleanup } from 'solid-js';
import type { TextHand } from '../code';
import type { Held, Near } from './held';
import { lineHeight } from './sight';

export interface Place {
  /** The number of the first line that is here. */
  readonly first: () => number;
  /** Runs what brings another text; `isElsewhere`: from another part of the file, asked for. */
  readonly still: (run: () => void, isElsewhere: boolean) => void;
  /** This element shows the text, if one does. `line`: somebody goes there now. */
  readonly bring: (element: HTMLElement | undefined, line: number | undefined) => void;
  /** To its start, or its end, which may have to come from the server. Answers once it is here. */
  readonly jump: (near: Near) => Promise<void>;
  readonly jumping: () => Near | undefined;
  readonly scroll: (event: { readonly currentTarget: HTMLElement }) => void;
}

export const createPlace = (file: {
  readonly held: () => Pick<Held, 'part' | 'seek'>;
  readonly hand: () => TextHand | undefined;
  /** So many lines of the file were above what was in sight when it was left. */
  readonly top: () => number;
  readonly onTop: (top: number) => void;
}): Place => {
  /** How far down it is to be, in pixels: asked again for each text that comes. */
  let aim: ((element: HTMLElement) => number) | undefined;
  /** Where that has scrolled to; somewhere else, and somebody reads on from there. */
  let scrolled = 0;
  /** What was scrolled so, and how far it was the last time: the text goes and comes back. */
  let scroller: HTMLElement | undefined;
  let left: number | undefined;
  const [jumping, setJumping] = createSignal<Near | undefined>();
  let closed = false;
  onCleanup(() => {
    closed = true;
  });

  const first = (): number => file.held().part()?.line ?? 1;
  const arrive = (): void => {
    if (scroller === undefined || aim === undefined) return;
    scroller.scrollTop = Math.max(0, aim(scroller));
    scrolled = scroller.scrollTop;
  };
  return {
    ...{ first, jumping },
    still: (run, isElsewhere) => {
      const change = (): void => {
        run();
        flush();
      };
      const hand = file.hand();
      // Another part begins at another line. Who has not scrolled stays where they were brought.
      const isPart = file.held().part() !== undefined;
      const isPlaced = isElsewhere || (isPart && hand?.view.scrollTop === scrolled);
      if (hand === undefined || isElsewhere) change();
      else hand.still(change);
      if (isPlaced) arrive();
    },
    bring: (element, line) => {
      const isNew = element !== undefined && element !== scroller;
      // Not at the very top: the lines before it say where one is.
      if (line !== undefined) {
        aim = (own) => (line - first()) * lineHeight(own) - own.clientHeight / 3;
      } else if (isNew && left !== undefined) {
        const was = left;
        aim = () => was;
      } else {
        const top = file.top();
        aim ??= (own) => (top + 1 - first()) * lineHeight(own);
      }
      if (element !== undefined) {
        scroller = element;
        if (line !== undefined || isNew || element.scrollTop === scrolled) arrive();
      }
      if (line !== undefined) void file.held().seek(line);
    },
    jump: async (near) => {
      aim = (own) => (near === 'end' ? own.scrollHeight : 0);
      setJumping(near);
      await file.held().seek(near);
      // Another one was asked for meanwhile.
      if (closed || jumping() !== near) return;
      setJumping(undefined);
      flush();
      arrive();
    },
    scroll: ({ currentTarget: element }) => {
      left = element.scrollTop;
      file.onTop(Math.round(left / lineHeight(element)) + first() - 1);
    },
  };
};
