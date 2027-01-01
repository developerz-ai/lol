// What is asked once for all who show it: the sidebar and the files window are two scripts, both
// loaded after the page, and the first of them that needs one of these makes it.
import type { Deck } from '../store/types';

type Asks = Pick<Deck, 'call'>;

/** The same one for the same deck. */
export const ofDeck = <T>(make: (deck: Asks) => T): ((deck: Asks) => T) => {
  const made = new WeakMap<Asks, T>();
  return (deck) => {
    const it = made.get(deck) ?? make(deck);
    made.set(deck, it);
    return it;
  };
};
