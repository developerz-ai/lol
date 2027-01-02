// The way around when the usual one broke: it reads nothing of what a relay sent, so it cannot
// break for the same reason. The settings are where a relay is taken off.

import type { JSX } from '@solidjs/web';
import { Icon } from '@ultimat3/ui';
import { iconServer } from '@ultimat3/ui/icons/server';
import { iconSettings } from '@ultimat3/ui/icons/settings';
import { useT } from '../parts/text';
import bar from './bottom-bar.module.scss';
import { linkOf } from './place';
import side from './sidebar.module.scss';

/** `bar`: in place of the one under the thumb, else of the one at the side. */
export function PlainNav(props: { readonly bar?: boolean | undefined }): JSX.Element {
  const t = useT();
  const item = (): string | undefined => (props.bar === true ? bar.item : side.link);
  return (
    <nav
      class={props.bar === true ? bar.bar : side.sidebar}
      data-edge-bar={props.bar === true ? '' : undefined}
      aria-label={t('deck.nav.label')}
    >
      <a class={item()} href={linkOf({ at: 'fleet' })}>
        <Icon glyph={iconServer} />
        {t('deck.fleet.title')}
      </a>
      <a class={item()} href={linkOf({ at: 'settings' })}>
        <Icon glyph={iconSettings} />
        {t('deck.nav.settings')}
      </a>
    </nav>
  );
}
