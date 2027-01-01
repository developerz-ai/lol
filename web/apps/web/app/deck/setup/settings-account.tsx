// Who one is here, and the ways out.

import type { JSX } from '@solidjs/web';
import type { Problem } from '@web/protocol';
import { createSignal, Show } from 'solid-js';
import { browserClient } from '../../../shared/browser-client';
import { Button } from '../parts/button';
import { Confirm } from '../parts/sheet';
import { useT } from '../parts/text';
import { Trouble } from '../parts/trouble';
import { useDeck } from '../store/context';
import { problemOf } from '../store/error';
import form from './form.module.scss';
import styles from './settings.module.scss';

export function AccountSettings(): JSX.Element {
  const t = useT();
  const deck = useDeck();
  const [asking, setAsking] = createSignal(false);
  const remove = async (): Promise<void> => {
    await browserClient.accountDelete({});
    deck.forget();
    location.assign('/');
  };
  return (
    <>
      <section class={styles.group}>
        <Show when={deck.me()}>
          {(me) => (
            <div class={styles.me}>
              <Show when={me().avatar}>
                {(avatar) => (
                  <img class={styles.avatar} src={avatar()} alt="" width="32" height="32" />
                )}
              </Show>
              <span class={styles.words}>
                <span class={styles.name}>{me().name}</span>
                <span class={styles.sub}>
                  {t('setup.account.signedInAs', { login: me().login })}
                </span>
              </span>
            </div>
          )}
        </Show>
        <Out />
      </section>
      <section class={styles.group}>
        <div>
          <Button kind="danger" onClick={() => setAsking(true)}>
            {t('setup.account.delete')}
          </Button>
        </div>
      </section>
      <Show when={asking()}>
        <Confirm
          title={t('setup.account.deleteTitle')}
          action={t('setup.account.delete')}
          onConfirm={remove}
          onClose={() => setAsking(false)}
        >
          {t('setup.account.deleteWords')}
        </Confirm>
      </Show>
    </>
  );
}

/** Out of this browser, or of every other one: somebody lost a phone, and sits at the laptop. */
function Out(): JSX.Element {
  const t = useT();
  const deck = useDeck();
  const [busy, setBusy] = createSignal(false);
  const [done, setDone] = createSignal(false);
  const [problem, setProblem] = createSignal<Problem | undefined>();
  const others = async (): Promise<void> => {
    setProblem(undefined);
    setBusy(true);
    try {
      await browserClient.sessionsEnd({});
      setDone(true);
    } catch (error) {
      setProblem(problemOf(error));
    } finally {
      setBusy(false);
    }
  };
  return (
    <>
      <div class={form.actions}>
        <form method="post" action="/auth/sign-out" onSubmit={() => deck.forget()}>
          <Button type="submit">{t('setup.account.signOut')}</Button>
        </form>
        <Button kind="quiet" busy={busy()} onClick={() => void others()}>
          {t('setup.account.signOutOthers')}
        </Button>
      </div>
      <p class={form.words} role="status">
        {done() ? t('setup.account.othersOut') : ''}
      </p>
      <Show when={problem()}>{(what) => <Trouble problem={what()} />}</Show>
    </>
  );
}
