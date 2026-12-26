// Whether this device is told when a task needs its person: the switch, or why there can be none.

import type { JSX } from '@solidjs/web';
import { createSignal, onSettled, Show } from 'solid-js';
import { Switch } from '../parts/field';
import { type DeckTranslator, useT } from '../parts/text';
import { devicePush, type PushState, pushPage } from './device-push';
import form from './form.module.scss';
import styles from './settings.module.scss';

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

export function PushSwitch(props: {
  /** Only where it can be switched on and is not: said in passing, beside something else. */
  readonly offer?: boolean;
}): JSX.Element {
  const t = useT();
  const [push, setPush] = createSignal<PushState | undefined>();
  const [offered, setOffered] = createSignal(false);
  const [failed, setFailed] = createSignal(false);
  const [busy, setBusy] = createSignal(false);
  const device = devicePush(pushPage());
  onSettled(() => {
    void device.state().then((state) => {
      setPush(state);
      setOffered(state === 'off');
    });
  });
  const turn = async (on: boolean): Promise<void> => {
    setBusy(true);
    const now = await (on ? device.on() : device.off());
    setFailed(now === 'failed');
    if (now !== 'failed') setPush(now);
    setBusy(false);
  };
  const impossible = (): boolean => push() === 'none' || push() === 'home-screen';
  return (
    <Show when={props.offer !== true || offered()}>
      <Show
        when={!impossible()}
        fallback={
          <>
            <h3 class={styles.name}>{t('setup.look.notify')}</h3>
            <p class={form.words}>{about(t, push() ?? 'off')}</p>
          </>
        }
      >
        <Switch
          label={t('setup.look.notify')}
          hint={about(t, failed() ? 'failed' : (push() ?? 'off'))}
          checked={push() === 'on'}
          disabled={busy()}
          onChange={(on) => void turn(on)}
        />
      </Show>
    </Show>
  );
}
