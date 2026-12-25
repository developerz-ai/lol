// What holds for this browser only: its colours, and whether it is told when a task waits.

import type { JSX } from '@solidjs/web';
import { browserThemeEnv, clearTheme, setTheme } from '@ultimat3/ui';
import { createSignal, onSettled, Show } from 'solid-js';
import { Choice, Switch } from '../parts/field';
import { type DeckTranslator, useT } from '../parts/text';
import { devicePush, type PushState, pushPage } from './device-push';
import form from './form.module.scss';
import styles from './settings.module.scss';

type Look = 'light' | 'dark' | 'system';

/** Nothing stored is the system's own. */
const chosenLook = (stored: string | null): Look =>
  stored === 'light' || stored === 'dark' ? stored : 'system';

const about = (t: DeckTranslator, state: PushState | 'failed'): string => {
  switch (state) {
    case 'denied':
      return t('setup.look.notifyDenied');
    case 'home-screen':
      return t('setup.look.notifyIos');
    case 'none':
      return t('setup.look.notifyNone');
    case 'failed':
      return t('setup.look.notifyFailed');
    case 'on':
    case 'off':
      return t('setup.look.notifyHint');
  }
};

export function DeviceSettings(): JSX.Element {
  const t = useT();
  const [look, setLook] = createSignal<Look>(chosenLook(browserThemeEnv().read()));
  const [push, setPush] = createSignal<PushState>('off');
  const [failed, setFailed] = createSignal(false);
  const [busy, setBusy] = createSignal(false);

  const device = devicePush(pushPage());
  onSettled(() => {
    void device.state().then(setPush);
  });

  const choose = (next: Look): void => {
    setLook(next);
    if (next === 'system') clearTheme();
    else setTheme(next);
  };
  const turn = async (on: boolean): Promise<void> => {
    setBusy(true);
    const now = await (on ? device.on() : device.off());
    setFailed(now === 'failed');
    if (now !== 'failed') setPush(now);
    setBusy(false);
  };
  const impossible = (): boolean => push() === 'none' || push() === 'home-screen';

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
        <Show
          when={!impossible()}
          fallback={
            <>
              <h3 class={styles.name}>{t('setup.look.notify')}</h3>
              <p class={form.words}>{about(t, push())}</p>
            </>
          }
        >
          <Switch
            label={t('setup.look.notify')}
            hint={about(t, failed() ? 'failed' : push())}
            checked={push() === 'on'}
            disabled={busy()}
            onChange={(on) => void turn(on)}
          />
        </Show>
      </section>
    </>
  );
}
