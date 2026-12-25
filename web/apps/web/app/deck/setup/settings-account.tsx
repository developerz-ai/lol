// Who one is here, and the two ways out.

import type { JSX } from '@solidjs/web';
import { createSignal, Show } from 'solid-js';
import { browserClient } from '../../../shared/browser-client';
import { Button } from '../parts/button';
import { Confirm } from '../parts/sheet';
import { useT } from '../parts/text';
import { useDeck } from '../store/context';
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
        <form method="post" action="/auth/sign-out" onSubmit={() => deck.forget()}>
          <Button type="submit">{t('setup.account.signOut')}</Button>
        </form>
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
