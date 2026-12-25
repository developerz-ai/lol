// The one way to read a string in the deck.

import type { JSX } from '@solidjs/web';
import type { CatalogSubset } from '@ultimat3/i18n/subset';
import { createContext, useContext } from 'solid-js';
import { type DeckTranslator, translatorOf } from './translator';

export type { DeckTranslator } from './translator';

const TextContext = createContext<DeckTranslator>();

export function Text(props: {
  readonly strings: CatalogSubset;
  readonly children: JSX.Element;
}): JSX.Element {
  return <TextContext value={translatorOf(props.strings)}>{props.children}</TextContext>;
}

/** An unknown key does not compile. */
export const useT = (): DeckTranslator => useContext(TextContext);
