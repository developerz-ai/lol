// What the parts of `@ultimat3/ui` need around them: which Solid draws them, the language, and
// the few words they say by themselves, in the deck's own.

import type { JSX } from '@solidjs/web';
import type { TranslateVars, Translator } from '@ultimat3/i18n';
import { setSolidRuntime, UiProvider } from '@ultimat3/ui';
import {
  createContext,
  createEffect,
  createMemo,
  createRoot,
  createSignal,
  getOwner,
  onCleanup,
  runWithOwner,
  untrack,
  useContext,
} from 'solid-js';
import { type DeckTranslator, useT } from './text';

/**
 * First thing in `mount`, and only there: the server loads this file as well, and with a real
 * Solid the kit's parts would look for an owner that a page drawn on the server has not.
 */
export const startKit = (): void => {
  // By name: handed over as a whole, all of Solid would stay in the script.
  setSolidRuntime({
    createContext,
    createEffect,
    createMemo,
    createRoot,
    createSignal,
    getOwner,
    onCleanup,
    runWithOwner,
    untrack,
    useContext,
  });
};

const SAYS = {
  'ui.close': 'deck.close',
  'ui.dismiss': 'deck.close',
  'ui.cancel': 'deck.keep',
  'ui.loading': 'deck.busy',
  'ui.results.empty': 'deck.select.none',
  'ui.select.clear': 'deck.select.clear',
  'ui.select.more': 'deck.select.more',
  'ui.select.none': 'deck.select.pick',
} as const;
const isSaid = (key: string): key is keyof typeof SAYS => Object.hasOwn(SAYS, key);

/** One it asks for and this table has not is loud, as everywhere: `⟦ui.…⟧`. */
export const kitWords = (t: DeckTranslator): Translator => {
  const say = (key: string, vars?: TranslateVars): string =>
    isSaid(key) ? t(SAYS[key], vars as never) : `⟦${key}⟧`;
  return Object.assign(say, {
    has: isSaid,
    raw: (key: string) => (isSaid(key) ? t.raw(SAYS[key]) : undefined),
    keys: () => Object.keys(SAYS),
    locale: t.locale,
  });
};

export function Kit(props: { readonly children: JSX.Element }): JSX.Element {
  const t = useT();
  return (
    <UiProvider locale={t.locale} t={kitWords(t)}>
      {props.children}
    </UiProvider>
  );
}
