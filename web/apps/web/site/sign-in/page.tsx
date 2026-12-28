// Where the deck sends somebody who is not signed in, and where a sign-in that failed ends.
import { defineRoute, island } from '@ultimat3/render';
import { Alert, Text } from '@ultimat3/ui';
import { useT } from '@web/i18n';
import { CHECK_PAGE, captchaKeys } from '../../shared/captcha';
import { GithubButton } from '../github-button';
import { Plain } from '../plain';
import styles from './page.module.scss';

const Check = island({
  src: './check.island.tsx',
  props: ['page', 'siteKey', 'title', 'waits', 'passed'],
});

/** The reasons `app/auth/routes.ts` sends. Anything else in the address says nothing. */
const REASONS = ['cancelled', 'again', 'github', 'broken', 'check', 'refused', 'blocked'] as const;
type Reason = (typeof REASONS)[number];
/** Red is for what broke, not for somebody who changed their mind. */
const BROKEN: ReadonlySet<Reason> = new Set(['github', 'broken', 'blocked']);

export const reasonIn = (url: string): Reason | null => {
  const why = new URL(url).searchParams.get('why');
  return REASONS.find((reason) => reason === why) ?? null;
};

export const config = defineRoute({
  render: 'ssr',
  // The check's script, where there is a check. Without hCaptcha's keys the page has none.
  hydrate: 'visible',
  offline: 'network-only',
  // measured: 14.8 kB of script and 1.1 of what wakes it, 0 without the keys — why: the button that
  // asks is 2 of it, the rest the framework's own way to the hub, the only one a page may take.
  budget: { js: '17kb' },
  load: ({ url }) => ({ why: reasonIn(url), siteKey: captchaKeys()?.siteKey ?? null }),
  meta: ({ t }) => ({
    title: t('hub.signIn.title'),
    description: t('hub.signIn.description'),
    robots: { index: false },
  }),
});

interface SignInData {
  readonly why: Reason | null;
  /** hCaptcha's, or `null` where nobody is asked. */
  readonly siteKey: string | null;
}

export function Page(props: { readonly data: SignInData }) {
  const t = useT();
  const { why, siteKey } = props.data;
  return (
    <Plain title={t('hub.signIn.title')} mood={why === null || why === 'check' ? 'open' : 'shut'}>
      {why === null ? null : (
        <Alert tone={BROKEN.has(why) ? 'danger' : 'neutral'}>
          <Text size="md">{t(`hub.signIn.why.${why}`)}</Text>
        </Alert>
      )}
      <Text as="p" size="lg" tone="muted">
        {t('hub.signIn.lede')}
      </Text>
      {siteKey === null ? (
        <GithubButton />
      ) : (
        <Check
          page={CHECK_PAGE}
          siteKey={siteKey}
          title={t('hub.signIn.check.title')}
          waits={t('hub.signIn.check.waits')}
          passed={t('hub.signIn.check.passed')}
        >
          <div class={styles.check} data-at="rest">
            <GithubButton />
            <p role="status" />
          </div>
          <noscript>
            <Text as="p" tone="muted">
              {t('hub.signIn.check.needsScript')}
            </Text>
          </noscript>
        </Check>
      )}
    </Plain>
  );
}
