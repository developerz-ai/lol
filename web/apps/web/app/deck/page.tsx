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
  // It is the page: it starts as soon as it is there, and what it is made of is named in the page's
  // head (`front-door.ts`, and for what it shares the framework, which names that for `idle`).
  hydrate: 'idle',
  offline: 'precache',
  // measured: 1192259 B (x build --target static) — why: the whole deck, and it counts what is
  // loaded later too: 503 kB of it is the terminal, 78 kB the kit, the owner’s wish. The files
  // window is 142 kB, loaded when it is opened: a tree one works in, tabs, search, what changed in
  // one column or two, and an editor in the colours of 40 languages with marks for what is new
  // (decision 033, which decided this number anew). What somebody waits for is the first
  // picture, and `deck.test.ts` holds that: 100 kB gzip at most, nothing of the window in it.
  // measured: 1208966 B (`bunx x build --target static`), 17 kB more than before: files that are
  // dropped on a folder, and replace another only as it was seen; the page without its site, one
  // list for every key that is shown, the empty pane, large trees and changes in groups; a phone's
  // keyboard over the page; and the flag before a server's name, the owner’s wish.
  // measured: 1210570 B, 1.6 kB more: a new server's key is shown before it gets a password, and a
  // line to lol outlives a reload.
  // measured: 1215990 B, 4.8 kB more: a text too large for one answer is read in parts, by its end
  // and by a line as well; what was typed in a file that is gone is saved as a new one; Ctrl+S and F7
  // for the whole window. Its download is the one of the viewers, who are not weighed here. Room:
  // 0.5 kB.
  // measured: 1217462 B, 1.5 kB more: a command that had no answer stands over the field by itself,
  // and is not sent as one text with the words typed since; what is sent again is the line as it went
  // out, and lines that were refused keep their order.
  // measured: 1217648 B, 0.2 kB more, and the number decided anew for it: what is typed right after a
  // window was closed arrives in the terminal under it. Room: 0.9 kB.
  // measured: 1224663 B, 7 kB more, and the number decided anew for them: what 39 faults took that
  // somebody found by using the page. The largest: where one was on each page, a file that goes on
  // uploading without its page, who is called back by a late answer, an undo that outlives a look at
  // the changes, what is typed in a new file before it is there. Room: 0 kB.
  // measured: 1224846 B, 0.2 kB more, and the number decided anew for it: what is typed for a new file
  // that is refused is kept when its name has no field any more, and who has gone on before something
  // has its name is not called back to the tree. Room: 0.9 kB.
  // What comes after that takes something away first, or this number is decided anew.
  budget: { js: '1197kb' },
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
