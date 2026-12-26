// What holds for this browser only: its colours, and whether it is told when a task waits.

import type { JSX } from '@solidjs/web';
import { browserThemeEnv, clearTheme, setTheme } from '@ultimat3/ui';
import { createSignal } from 'solid-js';
import { Choice } from '../parts/field';
import { useT } from '../parts/text';
import { PushSwitch } from './push-switch';
import styles from './settings.module.scss';

type Look = 'light' | 'dark' | 'system';

/** Nothing stored is the system's own. */
const chosenLook = (stored: string | null): Look =>
  stored === 'light' || stored === 'dark' ? stored : 'system';

export function DeviceSettings(): JSX.Element {
  const t = useT();
  const [look, setLook] = createSignal<Look>(chosenLook(browserThemeEnv().read()));

  const choose = (next: Look): void => {
    setLook(next);
    if (next === 'system') clearTheme();
    else setTheme(next);
  };
  return (
    <>
      <section class={styles.group}>
        <Choice
          label={t('setup.look.theme')}
          value={look()}
          options={[
            { value: 'system', label: t('setup.look.themeSystem') },
            { value: 'light', label: t('setup.look.themeLight') },
            { value: 'dark', label: t('setup.look.themeDark') },
          ]}
          onChange={choose}
        />
      </section>
      <section class={styles.group}>
        <PushSwitch />
      </section>
    </>
  );
}
