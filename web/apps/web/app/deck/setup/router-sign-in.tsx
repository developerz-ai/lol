// A router gives its key itself: the page shows a code, one approves it there, and the relay has
// the key. Nobody copies anything, and nothing has to be pressed here afterwards.

import type { JSX } from '@solidjs/web';
import type { Problem, Provider } from '@web/protocol';
import { createEffect, createSignal, Show } from 'solid-js';
import { Button, LinkButton } from '../parts/button';
import { CopyCode } from '../parts/code';
import { TextField } from '../parts/field';
import { deviceCode } from '../parts/from-relay';
import { useT } from '../parts/text';
import { Trouble } from '../parts/trouble';
import { webPage } from '../parts/web-page';
import { useDeck } from '../store/context';
import { problemOf } from '../store/error';
import type { RelayLink } from '../store/types';
import styles from './form.module.scss';
import { type Asked, signedIn } from './router';

interface Waiting extends Asked {
  readonly page: string;
  readonly code: string;
  readonly failed: object | undefined;
}

export function RouterSignIn(props: {
  readonly relay: RelayLink;
  readonly onDone: (provider: Provider) => void;
  readonly onCancel?: (() => void) | undefined;
}): JSX.Element {
  const t = useT();
  const deck = useDeck();
  const [address, setAddress] = createSignal('');
  const [waiting, setWaiting] = createSignal<Waiting | undefined>();
  const [problem, setProblem] = createSignal<Problem | undefined>();
  const [busy, setBusy] = createSignal(false);

  const begin = async (): Promise<void> => {
    if (busy()) return; // Enter is not locked as the button is
    const asked = address().trim();
    if (asked === '') return;
    setProblem(undefined);
    setBusy(true);
    const before = props.relay.providers();
    const failed = props.relay.providerFailed();
    try {
      const sent = await deck.call(props.relay.id, 'provider.connect', { url: asked });
      const page = webPage(sent.url);
      const code = deviceCode(sent.code);
      if (page === undefined) {
        setProblem({ code: 'router_failed', message: t('setup.provider.badPage') });
      } else if (code === undefined) {
        setProblem({ code: 'router_failed', message: t('setup.provider.badCode') });
      } else setWaiting({ asked, page, code, before, failed });
    } catch (error) {
      setProblem(problemOf(error));
    } finally {
      setBusy(false);
    }
  };

  createEffect(
    () => {
      const now = waiting();
      if (now === undefined) return undefined;
      const failed = props.relay.providerFailed();
      return {
        done: signedIn(props.relay.providers(), now),
        why: failed !== now.failed && failed?.url === now.asked ? failed.why : undefined,
      };
    },
    (end) => {
      if (end?.done === undefined && end?.why === undefined) return;
      setWaiting(undefined);
      if (end.done === undefined) setProblem(end.why);
      else {
        setAddress('');
        props.onDone(end.done);
      }
    },
  );

  return (
    <Show
      when={waiting()}
      fallback={
        <>
          <TextField
            label={t('setup.provider.address')}
            hint={t('setup.provider.routerHint')}
            machine
            value={address()}
            placeholder={t('setup.provider.routerExample')}
            onInput={setAddress}
            onEnter={() => void begin()}
          />
          <Show when={problem()}>{(what) => <Trouble problem={what()} />}</Show>
          <div class={styles.actions}>
            <Button
              kind="primary"
              busy={busy()}
              disabled={address().trim() === ''}
              onClick={() => void begin()}
            >
              {t('setup.provider.connect')}
            </Button>
            <Show when={props.onCancel}>
              {(cancel) => (
                <Button kind="quiet" onClick={() => cancel()()}>
                  {t('deck.cancel')}
                </Button>
              )}
            </Show>
          </div>
        </>
      }
    >
      {(now) => (
        <div class={styles.part}>
          <p class={styles.words}>{t('setup.provider.approve')}</p>
          <CopyCode large text={now().code} />
          <div class={styles.actions}>
            <LinkButton away kind="primary" href={now().page}>
              {t('setup.provider.open', { host: new URL(now().page).host })}
            </LinkButton>
            <Button kind="quiet" onClick={() => setWaiting(undefined)}>
              {t('deck.cancel')}
            </Button>
          </div>
          <p class={styles.words} role="status">
            {t('setup.provider.waiting')}
          </p>
        </div>
      )}
    </Show>
  );
}
