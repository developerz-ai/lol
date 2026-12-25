import { createContext, useContext } from 'solid-js';
import type { Deck } from './types';

export const DeckContext = createContext<Deck>();

/** What the deck knows and can ask for. `types.ts` is its interface. */
export const useDeck = (): Deck => useContext(DeckContext);
