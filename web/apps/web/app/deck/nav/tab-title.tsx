// The browser's tab says how many wait for you, in its title, its picture, and on the icon of an
// installed app.
import { createEffect } from 'solid-js';
import { favicon } from '../parts/favicon';
import { type DeckTranslator, useT } from '../parts/text';
import { useDeck } from '../store/context';
import type { Deck } from '../store/types';
import { useNav } from './nav';
import type { Place } from './place';

const titleOf = (t: DeckTranslator, deck: Deck, place: Place): string => {
  const waiting = deck.needs().length;
  const name = ((): string => {
    if (place.at === 'session') return deck.session(place.session)?.name ?? t('deck.fleet.title');
    if (place.at === 'box') return deck.box(place.box)?.name ?? t('deck.fleet.title');
    return place.at === 'settings' ? t('deck.nav.settings') : t('deck.fleet.title');
  })();
  return waiting === 0 ? t('deck.tab', { name }) : t('deck.tabWaiting', { name, waiting });
};

export function TabTitle(): null {
  const t = useT();
  const deck = useDeck();
  const nav = useNav();
  createEffect(
    () => titleOf(t, deck, nav.place()),
    (title) => {
      document.title = title;
    },
  );
  createEffect(
    () => deck.needs().length,
    (waiting) => {
      const icon = document.querySelector<HTMLLinkElement>(
        'link[rel="icon"][type="image/svg+xml"]',
      );
      if (icon !== null) icon.href = favicon(waiting > 0);
      else {
        const link = document.createElement('link');
        link.rel = 'icon';
        link.type = 'image/svg+xml';
        link.href = favicon(waiting > 0);
        document.head.append(link);
      }
      // Not in every browser, and refused where the app is not installed.
      void navigator.setAppBadge?.(waiting).catch(() => undefined);
    },
  );
  return null;
}
