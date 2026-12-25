// What an address that is not kept on the device answers without a network. The deck is kept.
import { defineRoute } from '@ultimat3/render';
import { Link, Text } from '@ultimat3/ui';
import { useT } from '@web/i18n';
import { Plain } from '../plain';

export const config = defineRoute({
  render: 'static',
  offline: 'precache',
  hydrate: 'never',
  budget: { js: '0kb' },
  meta: ({ t }) => ({
    title: t('hub.offline.title'),
    description: t('hub.offline.description'),
    robots: { index: false },
  }),
});

export function Page() {
  const t = useT();
  return (
    <Plain title={t('hub.offline.title')} mood="shut">
      <Text as="p" size="lg" tone="muted">
        {t('hub.offline.description')}
      </Text>
      <Link appearance="button" size="lg" href="/deck">
        {t('hub.offline.deck')}
      </Link>
    </Plain>
  );
}
