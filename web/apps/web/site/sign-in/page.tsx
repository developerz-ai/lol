// Where the deck sends somebody who is not signed in, and where a sign-in that failed ends.
import { defineRoute } from '@ultimat3/render';
import { Alert, Text } from '@ultimat3/ui';
import { useT } from '@web/i18n';
import { GithubButton } from '../github-button';
import { Plain } from '../plain';

/** The reasons `app/auth/routes.ts` sends. Anything else in the address says nothing. */
const REASONS = ['cancelled', 'again', 'github', 'broken'] as const;
type Reason = (typeof REASONS)[number];
/** Red is for what broke, not for somebody who changed their mind. */
const BROKEN: ReadonlySet<Reason> = new Set(['github', 'broken']);

export const reasonIn = (url: string): Reason | null => {
  const why = new URL(url).searchParams.get('why');
  return REASONS.find((reason) => reason === why) ?? null;
};

export const config = defineRoute({
  render: 'ssr',
  hydrate: 'never',
  offline: 'network-only',
  budget: { js: '0kb' },
  load: ({ url }) => ({ why: reasonIn(url) }),
  meta: ({ t }) => ({
    title: t('hub.signIn.title'),
    description: t('hub.signIn.description'),
    robots: { index: false },
  }),
});

export function Page(props: { readonly data: { readonly why: Reason | null } }) {
  const t = useT();
  const { why } = props.data;
  return (
    <Plain title={t('hub.signIn.title')} mood={why === null ? 'open' : 'shut'}>
      {why === null ? null : (
        <Alert tone={BROKEN.has(why) ? 'danger' : 'neutral'}>
          <Text size="md">{t(`hub.signIn.why.${why}`)}</Text>
        </Alert>
      )}
      <Text as="p" size="lg" tone="muted">
        {t('hub.signIn.lede')}
      </Text>
      <GithubButton />
    </Plain>
  );
}
