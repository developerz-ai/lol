// A part of the page that breaks takes no other with it: whatever a relay sent, one can still get to
// the settings and take that relay off.

import type { JSX } from '@solidjs/web';
import { Errored } from 'solid-js';
import { isUnloaded } from '../parts/later';
import { useDeck } from '../store/context';

/**
 * What to do about a part that broke; answers whether it only did not load. The page says that
 * something is wrong, the console what. What was kept of the relays goes, or the next visit breaks
 * as well; it stays when they have nothing to do with it.
 */
export const useBreakage = (): ((error: unknown) => boolean) => {
  const deck = useDeck();
  return (error) => {
    reportError(error);
    if (isUnloaded(error)) return true;
    deck.distrust();
    return false;
  };
};

export function Apart(props: {
  readonly instead?: JSX.Element;
  readonly children: JSX.Element;
}): JSX.Element {
  const broke = useBreakage();
  return (
    <Errored
      fallback={(error) => {
        broke(error());
        return props.instead;
      }}
    >
      {props.children}
    </Errored>
  );
}
