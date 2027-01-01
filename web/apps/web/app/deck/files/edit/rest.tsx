// The download of a text that is not all here. The viewers have one, so theirs is put into the head of
// this file: the deck is weighed with all it brings itself.

import type { JSX } from '@solidjs/web';
import type { Problem } from '@web/protocol';
import { onCleanup, onSettled, untrack } from 'solid-js';
import { useT } from '../../parts/text';
import { useDeck } from '../../store/context';
import type { DeckId } from '../../store/types';
import { loadLook, readerOn, unloaded } from '../look/load';

export function Rest(props: {
  readonly box: DeckId;
  readonly path: string;
  readonly onFail: (why: Problem) => void;
}): JSX.Element {
  const t = useT();
  const deck = useDeck();
  const { box, path, onFail } = untrack(() => ({ ...props }));
  let root!: HTMLElement;
  let stop: (() => void) | undefined;
  let closed = false;
  const start = async (): Promise<void> => {
    try {
      const { rest } = await loadLook();
      if (!closed) stop = rest?.(root, { path, read: readerOn(deck, box), fail: onFail });
    } catch {
      if (!closed) onFail(unloaded(t));
    }
  };
  onSettled(() => void start());
  onCleanup(() => {
    closed = true;
    stop?.();
  });
  return <div style={{ display: 'contents' }} ref={(element) => (root = element)} />;
}
