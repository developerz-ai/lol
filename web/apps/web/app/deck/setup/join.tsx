// Where a join link leads: which relay it is, what it will hold, and one button.

import type { JSX } from '@solidjs/web';
import type { Problem } from '@web/protocol';
import { createEffect, createMemo, createSignal, onCleanup, Show } from 'solid-js';
import { useNav } from '../nav/nav';
import { Button } from '../parts/button';
import { TextField } from '../parts/field';
import { PageHeader } from '../parts/header';
import { useT } from '../parts/text';
import { useToast } from '../parts/toast';
import { Trouble } from '../parts/trouble';
import { useDeck } from '../store/context';
import { problemOf } from '../store/error';
import styles from './form.module.scss';
import page from './page.module.scss';
import { wantsPassword } from './relay-form';

interface Given {
  readonly address: string;
  readonly password?: string | undefined;
}

export function Join(props: Given): JSX.Element {
  const t = useT();
  const deck = useDeck();
  const nav = useNav();
  const toast = useToast();
  let gone = false;
  onCleanup(() => {
    gone = true;
  });
  /** What the link said, kept when its password goes out of the address: for that relay alone. */
  const given = createMemo((before: Given | undefined): Given => {
    const { address, password } = props;
    return before?.address === address && password === undefined ? before : { address, password };
  });
  const [password, setPassword] = createSignal(() => given().password ?? '');
  const [problem, setProblem] = createSignal((): Problem | undefined => {
    // Of the relay before this one.
    given();
    return undefined;
  });
  const [busy, setBusy] = createSignal(false);
  const asks = createMemo(() => given().password === undefined || wantsPassword(problem()));
  const known = createMemo(() =>
    deck.relays().find((relay) => hostOf(relay.address) === hostOf(props.address)),
  );
  const isIn = (): boolean => known()?.state() === 'online';

  // Out of the address bar and the history as soon as the hub knows who this is. Not before: the
  // way over the sign-in takes the whole link along, and only from there.
  createEffect(
    () => (deck.ready() && props.password !== undefined ? props.address : undefined),
    (address) => {
      if (address !== undefined) nav.go({ at: 'join', address }, { replace: true });
    },
  );

  const on = (): void =>
    nav.go(deck.boxIds().length === 0 ? { at: 'setup' } : { at: 'fleet' }, { replace: true });
  const join = async (): Promise<void> => {
    if (busy()) return; // Enter is not locked as the button is
    setProblem(undefined);
    setBusy(true);
    const { address } = props;
    /** Whoever went on meanwhile, or to another link, stays where they are and hears of it there. */
    const isElsewhere = (): boolean => gone || props.address !== address;
    try {
      const secret = password().trim();
      await deck.join(secret === '' ? { address } : { address, password: secret });
      if (isElsewhere()) toast.say(t('setup.join.joined', { name: hostOf(address) }));
      else on();
    } catch (error) {
      if (isElsewhere()) toast.fail(error);
      else setProblem(problemOf(error));
    }
    setBusy(false);
  };

  return (
    <>
      <PageHeader title={t('setup.join.title')} />
      <div class={page.page}>
        <div class={styles.form}>
          <h2 class={page.host}>{hostOf(props.address)}</h2>
          <Show
            when={isIn()}
            fallback={
              <>
                <p class={styles.words}>{t('setup.join.words')}</p>
                <Show when={asks()}>
                  <TextField
                    label={t('setup.join.password')}
                    hint={t('setup.join.passwordHint')}
                    type="secret"
                    autofocus
                    value={password()}
                    onInput={setPassword}
                    onEnter={() => void join()}
                  />
                </Show>
                <Show when={problem()}>{(what) => <Trouble problem={what()} />}</Show>
                <div class={styles.actions}>
                  <Button kind="primary" busy={busy()} onClick={() => void join()}>
                    {t('setup.join.button')}
                  </Button>
                </div>
              </>
            }
          >
            <p class={styles.words}>{t('setup.join.known')}</p>
            <div class={styles.actions}>
              <Button kind="primary" onClick={on}>
                {t('setup.join.toServers')}
              </Button>
            </div>
          </Show>
        </div>
      </div>
    </>
  );
}

/** `relay.example.com`, however it is written. */
export const hostOf = (address: string): string => {
  const full = /^[a-z][a-z0-9+.-]*:\/\//i.test(address) ? address : `https://${address}`;
  return URL.canParse(full) ? new URL(full).host : address;
};
