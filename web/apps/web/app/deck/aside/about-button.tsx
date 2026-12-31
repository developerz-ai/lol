// The button at the right end of a page's head, and its key: hides the sidebar below it and shows it
// again; on a small window it lays the same over the page.

import type { JSX } from '@solidjs/web';
import { iconPanelRight } from '@ultimat3/ui/icons/panel-right';
import { useCloser } from '../nav/closer';
import { useNav } from '../nav/nav';
import { shortcutOf } from '../nav/shortcut-of';
import { hearKeys } from '../nav/shortcuts';
import { useSide } from '../nav/side';
import { IconButton } from '../parts/button';
import { BESIDE, createMedia } from '../parts/media';
import { useT } from '../parts/text';

export function AboutButton(): JSX.Element {
  const t = useT();
  const nav = useNav();
  const closer = useCloser();
  const { right } = useSide();
  const fits = createMedia(BESIDE);
  const press = (): void => {
    if (fits()) right.toggle();
    else nav.open({ name: 'about' });
  };
  hearKeys((event) => {
    if (shortcutOf(event, true)?.does !== 'about') return false;
    if (nav.sheet()?.name === 'about') nav.close();
    // Over anything else it waits: nothing takes its place.
    else if (nav.sheet() === undefined && closer.asks() === undefined) press();
    return true;
  });
  return (
    <IconButton
      icon={iconPanelRight}
      label={t('deck.about.label')}
      keys="alt+shift+g"
      pressed={fits() ? !right.isHidden() : undefined}
      onClick={press}
    />
  );
}
