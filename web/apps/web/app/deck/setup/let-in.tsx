// A server that does not let the relay in: its password once, or the key put there by hand. And one
// that is not who it was: whether it was installed anew only its owner knows.

import type { JSX } from '@solidjs/web';
import type { Box, Input, Problem } from '@web/protocol';
import { createMemo, createSignal, Show } from 'solid-js';
import { Button } from '../parts/button';
import { TextField } from '../parts/field';
import { Confirm } from '../parts/sheet';
import { useT } from '../parts/text';
import { Trouble } from '../parts/trouble';
import { useDeck } from '../store/context';
import { problemOf } from '../store/error';
import form from './form.module.scss';
import { keyCommand } from './key-command';
import { KeyLine } from './key-line';
import { addressOf } from './servers';

export interface LetInProps {
  readonly box: Box;
  /** Somebody said that this is not their server. */
  readonly onNo?: (() => void) | undefined;
}

export function LetIn(props: LetInProps): JSX.Element {
  const t = useT();
  const deck = useDeck();
  const [password, setPassword] = createSignal('');
  const [asking, setAsking] = createSignal(false);
  const [sure, setSure] = createSignal(false);
  const [problem, setProblem] = createSignal<Problem | undefined>();
  const key = (): string | undefined => deck.relayOf(props.box.id)?.key()?.publicKey;
  const why = createMemo((): Problem | undefined => problem() ?? props.box.why);
  /** The fingerprint it shows now, when that is what is wrong. */
  const stranger = createMemo((): string | undefined =>
    props.box.why?.code === 'host_key_changed' ? props.box.why.seen : undefined,
  );
  const busy = (): boolean => asking() || props.box.state === 'connecting';

  const reconnect = async (how: Omit<Input<'box.reconnect'>, 'box'>): Promise<void> => {
    if (busy()) return;
    setAsking(true);
    setProblem(undefined);
    try {
      await deck.call(props.box.id, 'box.reconnect', { box: props.box.id, ...how });
      setPassword('');
    } catch (error) {
      setProblem(problemOf(error));
    }
    setAsking(false);
  };
  /** Only to a server that is who it was: a stranger would get to know it. */
  const signIn = (): void => {
    if (password() !== '' && stranger() === undefined) void reconnect({ password: password() });
  };

  return (
    <Show
      when={stranger()}
      fallback={
        <div class={form.form}>
          <Show when={why()}>
            {/* Its fix is the two ways below. */}
            {(what) => <Trouble problem={{ code: what().code, message: what().message }} />}
          </Show>
          <TextField
            label={t('setup.box.password', { user: addressOf(props.box) })}
            hint={t('setup.box.passwordHint')}
            type="secret"
            value={password()}
            onInput={setPassword}
            onEnter={signIn}
          />
          <div class={form.actions}>
            <Button kind="primary" busy={busy()} disabled={password() === ''} onClick={signIn}>
              {t('setup.box.byPassword')}
            </Button>
          </div>
          <Show when={key()}>
            {(publicKey) => (
              <div class={form.part}>
                <p class={form.words}>{t('setup.box.byKey')}</p>
                <KeyLine line={keyCommand(publicKey(), [props.box])} />
                <div>
                  <Button busy={busy()} onClick={() => void reconnect({})}>
                    {t('setup.box.again')}
                  </Button>
                </div>
              </div>
            )}
          </Show>
        </div>
      }
    >
      {(seen) => (
        <div class={form.form} role="alert">
          <p class={form.lead}>{t('setup.box.stranger')}</p>
          <p class={form.words}>{t('setup.box.strangerWords')}</p>
          <p class={form.print}>{seen()}</p>
          <Show when={problem()}>{(what) => <Trouble problem={what()} />}</Show>
          <div class={form.actions}>
            <Button busy={busy()} onClick={() => setSure(true)}>
              {t('setup.box.strangerYes')}
            </Button>
            <Button onClick={() => props.onNo?.()}>{t('setup.box.strangerNo')}</Button>
          </div>
          <Show when={sure()}>
            <Confirm
              title={t('setup.box.strangerTitle', { name: props.box.name })}
              action={t('setup.box.strangerTrust')}
              onConfirm={() =>
                deck.call(props.box.id, 'box.reconnect', { box: props.box.id, accept: seen() })
              }
              onClose={() => setSure(false)}
            >
              {t('setup.box.strangerSure')}
            </Confirm>
          </Show>
        </div>
      )}
    </Show>
  );
}
