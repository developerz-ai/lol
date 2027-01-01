// What holds for this browser only: whether lol is an app here, and whether it is told when a task
// waits.

import type { JSX } from '@solidjs/web';
import { InstallRow } from './install-row';
import { PushSwitch } from './push-switch';
import styles from './settings.module.scss';

export function DeviceSettings(): JSX.Element {
  return (
    <>
      <InstallRow />
      <section class={styles.group}>
        <PushSwitch />
      </section>
    </>
  );
}
