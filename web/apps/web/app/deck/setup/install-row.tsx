// lol as an app: the button where the browser has one to offer, the way there on an iPhone, and
// nothing where it is one already or cannot be.

import type { JSX } from '@solidjs/web';
import { createSignal, onSettled, Show } from 'solid-js';
import { Button } from '../parts/button';
import { useT } from '../parts/text';
import { useToast } from '../parts/toast';
import form from './form.module.scss';
import { installer } from './install';
import styles from './settings.module.scss';

export function InstallRow(): JSX.Element {
  const t = useT();
  const toast = useToast();
  const app = installer();
  const [can, setCan] = createSignal(app?.canInstall() ?? false);
  onSettled(() => app?.canInstall.subscribe(setCan));
  const isPhone = app !== undefined && app.iosGuidance !== null;
  const install = (): void => {
    // Whatever somebody answers there: the browser asks once for each offer, and makes another.
    void app?.prompt().catch(toast.fail);
  };
  return (
    <Show when={can() || isPhone}>
      <section class={styles.group}>
        <div class={styles.head}>
          <div class={styles.words}>
            <h3 class={styles.name}>{isPhone ? t('setup.app.toHome') : t('setup.app.install')}</h3>
            <p class={form.words}>{t('setup.app.is')}</p>
          </div>
          <Show when={can()}>
            <Button onClick={install}>{t('setup.app.button')}</Button>
          </Show>
        </div>
        <Show when={isPhone}>
          <ol class={styles.steps}>
            <li>{t('setup.app.stepShare')}</li>
            <li>{t('setup.app.stepAdd')}</li>
          </ol>
        </Show>
      </section>
    </Show>
  );
}
