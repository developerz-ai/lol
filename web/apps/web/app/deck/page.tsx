// The one document of the signed-in app. The same for everybody: who you are, your relays and the
// place in the address (`/deck#/box/…`) are the island's to read, so the page can be kept in the
// browser and the hub never sees which server you look at. Drawn on request because app/ knows
// nothing else; it asks nobody and loads nothing.
import { defineRoute, island } from '@ultimat3/render';
import { useT } from '@web/i18n';
import styles from './page.module.scss';

const Deck = island({ src: './deck.island.tsx', props: [] });

export const config = defineRoute({
  render: 'ssr',
  // It is the page: it starts as soon as it is there.
  hydrate: 'visible',
  offline: 'precache',
  // measured: 1192259 B (x build --target static) — why: the whole deck, and it counts what is
  // loaded later too: 503 kB of it is the terminal, 78 kB the kit, the owner’s wish. The files
  // window is 142 kB, loaded when it is opened: a tree one works in, tabs, search, what changed in
  // one column or two, and an editor in the colours of 40 languages with marks for what is new
  // (decision 033, which decided this number anew). What somebody waits for is the first
  // picture, and `deck.test.ts` holds that: 100 kB gzip at most, nothing of the window in it. Room:
  // 6.8 kB. What comes after that takes something away first, or this number is decided anew.
  budget: { js: '1171kb' },
  meta: ({ t }) => ({
    title: t('shell.deck.title'),
    description: t('shell.deck.description'),
    robots: { index: false },
  }),
});

export function Page() {
  const t = useT();
  return (
    <Deck>
      <main class={styles.wait}>
        <p>{t('shell.deck.loading')}</p>
      </main>
    </Deck>
  );
}
