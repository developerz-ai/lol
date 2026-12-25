// What a visitor sees: what this is, one button, the deck itself, and what it takes to have one.
import { asset, defineRoute, island } from '@ultimat3/render';
import { Container, CopyButton, Link, Stack } from '@ultimat3/ui';
import { useT } from '@web/i18n';
import { RELAY_INSTALL } from '../shared/relay-install';
import { GithubButton } from './github-button';
import './kit/sheets';
import { Mark } from './mark';
import styles from './page.module.scss';

const DOCS = 'https://developerz-ai.github.io/lol/';
const GUIDE = `${DOCS}guide/web.html`;
const SOURCE = 'https://github.com/developerz-ai/lol';

const Copy = island({ src: './copy.island.tsx', props: ['value', 'copied'] });

export const config = defineRoute({
  render: 'static',
  // The button copies at the first press, so its script is there when it comes into view. Whoever
  // does not scroll that far loads none.
  hydrate: 'visible',
  offline: 'precache',
  // measured: 1.7 kB of script and 1.1 of what wakes it — why: one button that copies.
  budget: { js: '4kb' },
  meta: ({ t }) => ({
    title: t('hub.home.title'),
    description: t('hub.home.description'),
    og: {
      siteName: 'lol',
      image: {
        url: asset('assets/og.png'),
        width: 1200,
        height: 630,
        type: 'image/png',
        alt: t('hub.home.card'),
      },
    },
    twitter: { card: 'summary_large_image' },
  }),
});

const DARK = '(prefers-color-scheme: dark)';
/** One clear pixel. */
const NOTHING = 'data:image/gif;base64,R0lGODlhAQABAIAAAAAAAP///yH5BAEAAAAALAAAAAABAAEAAAIBRAA7';

/**
 * The deck over made-up servers, as `app/deck/stage` draws it. By hand and not `<Image>`: the kit's
 * has sources by format and by width, and this one goes by theme.
 */
const Desk = (props: { readonly alt: string }) => (
  <picture class={styles.desk}>
    {/* A phone does not show it, and does not load it either. */}
    <source media="(max-width: 767px)" srcset={NOTHING} />
    <source media={DARK} srcset={asset('assets/deck-desktop-dark.webp')} />
    <img src={asset('assets/deck-desktop-light.webp')} alt={props.alt} width="1600" height="1000" />
  </picture>
);

const Phone = (props: { readonly alt: string }) => (
  <picture class={styles.phone}>
    <source media={DARK} srcset={asset('assets/deck-phone-dark.webp')} />
    <img
      src={asset('assets/deck-phone-light.webp')}
      alt={props.alt}
      width="780"
      height="1688"
      fetchpriority="high"
    />
  </picture>
);

export function Page() {
  const t = useT();
  const copy = { label: t('hub.home.copy'), copied: t('hub.home.copied') };
  return (
    <Container size="lg" gutter={5} class={styles.page}>
      <Stack as="header" direction="row" align="center" justify="between">
        <Mark mood="laughs" />
        <Link href={DOCS} tone="inherit" underline="always" externalHint={t('hub.newTab')}>
          {t('hub.home.docs')}
        </Link>
      </Stack>
      <main>
        <section class={styles.hero}>
          <Stack gap={8} align="start">
            <h1>
              <span>{t('hub.home.headline')}</span> <span>{t('hub.home.headlineYou')}</span>
            </h1>
            <GithubButton />
          </Stack>
          <Phone alt={t('hub.home.phone')} />
          <Desk alt={t('hub.home.picture')} />
        </section>
        <dl class={styles.facts}>
          <dt>{t('hub.home.awayTitle')}</dt>
          <dd>{t('hub.home.awayBody')}</dd>
          <dt>{t('hub.home.seeTitle')}</dt>
          <dd>{t('hub.home.seeBody')}</dd>
          <dt>{t('hub.home.keysTitle')}</dt>
          <dd>
            <p>{t('hub.home.keysBody')}</p>
            <div class={styles.install}>
              {/* It scrolls on a phone, and what scrolls must be reached by keyboard. */}
              <code tabindex="0">{RELAY_INSTALL}</code>
              <Copy value={RELAY_INSTALL} copied={copy.copied}>
                <CopyButton
                  value={RELAY_INSTALL}
                  label={copy.label}
                  copiedLabel={copy.copied}
                  size="lg"
                />
              </Copy>
            </div>
          </dd>
        </dl>
      </main>
      <Stack as="footer" direction="row" gap={6} class={styles.foot}>
        <Link href={GUIDE} tone="inherit" underline="always" externalHint={t('hub.newTab')}>
          {t('hub.home.guide')}
        </Link>
        <Link href={SOURCE} tone="inherit" underline="always" externalHint={t('hub.newTab')}>
          {t('hub.home.source')}
        </Link>
      </Stack>
    </Container>
  );
}
