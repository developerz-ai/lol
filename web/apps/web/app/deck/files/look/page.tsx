// The page the viewers belong to. Nobody has to open it: the files window reads here what their
// script is called (`load.ts`). It is a page of its own so that its weight is its own, too: what the
// deck can load is weighed with the deck, and kept on every device by the service worker.
import { defineRoute, island } from '@ultimat3/render';
import { useT } from '@web/i18n';
import styles from '../../page.module.scss';

const Viewers = island({ src: './look.island.tsx', props: [] });

export const config = defineRoute({
  render: 'ssr',
  // Never by itself: it has no file here.
  hydrate: 'interaction',
  offline: 'network-only',
  // measured: 3475763 B (x build --target static) — why: every viewer there is. Nobody loads all of
  // it: a picture is 118 kB with the frame around it, a PDF 1.9 MB, most of that pdf.js's worker, a
  // model 0.8 MB, a Word file 0.4 MB. Tables, notebooks, databases, archives and fonts are 126 kB
  // together, as lol reads them itself.
  budget: { js: '3395kb' },
  meta: ({ t }) => ({
    title: t('look.page.title'),
    description: t('look.page.description'),
    robots: { index: false },
  }),
});

export function Page() {
  const t = useT();
  return (
    <Viewers>
      <main class={styles.wait}>
        <p>{t('look.page.words')}</p>
      </main>
    </Viewers>
  );
}
