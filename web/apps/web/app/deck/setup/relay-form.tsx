// Joining a relay with what its installation printed, or with its address and password.

import type { JSX } from '@solidjs/web';
import type { Problem } from '@web/protocol';
import { createMemo, createSignal, Show, untrack } from 'solid-js';
import { RELAY_INSTALL } from '../../../shared/relay-install';
import { Button } from '../parts/button';
import { CopyCode } from '../parts/code';
import { TextField } from '../parts/field';
import { useT } from '../parts/text';
import { Trouble } from '../parts/trouble';
import { useDeck } from '../store/context';
import { problemOf } from '../store/error';
import type { RelayLink } from '../store/types';
import styles from './form.module.scss';
import { type JoinInput, reachesLocal, readJoin } from './join-link';

/** What a relay says to somebody whose password it wants. */
export const wantsPassword = (problem: Problem | undefined): boolean =>
  problem?.code === 'not_member' || problem?.code === 'bad_password';

export function RelayForm(props: {
  /** One that is known and wants its password. */
  readonly address?: string | undefined;
  readonly onJoined: (relay: RelayLink) => void;
}): JSX.Element {
  const t = useT();
  const deck = useDeck();
  // To begin with: what is typed does not change because the list of relays does.
  const [text, setText] = createSignal(untrack(() => props.address) ?? '');
  const [password, setPassword] = createSignal('');
  const [wrong, setWrong] = createSignal(false);
  const [problem, setProblem] = createSignal<Problem | undefined>();
  const [busy, setBusy] = createSignal(false);

  const read = createMemo((): JoinInput | null => readJoin(text(), reachesLocal(location)));
  /** An address has no password in it, and a link may have an old one. */
  const asksPassword = (): boolean =>
    (read() !== null && read()?.password === undefined) || wantsPassword(problem());

  const join = async (): Promise<void> => {
    if (busy()) return; // Enter is not locked as the button is
    const input = read();
    // Only what is seen counts: an older try must not win over the link pasted now.
    const typed = asksPassword() ? password().trim() : '';
    setProblem(undefined);
    setWrong(input === null);
    if (input === null) return;
    setBusy(true);
    try {
      const secret = typed === '' ? input.password : typed;
      const { address } = input;
      props.onJoined(
        await deck.join(secret === undefined ? { address } : { address, password: secret }),
      );
    } catch (error) {
      setProblem(problemOf(error));
    } finally {
      setBusy(false);
    }
  };

  return (
    <div class={styles.form}>
      <div class={styles.part}>
        <p class={styles.words}>{t('setup.relay.own')}</p>
        <CopyCode text={RELAY_INSTALL} />
        <p class={styles.words}>{t('setup.relay.ownThen')}</p>
      </div>
      <TextField
        label={t('setup.relay.link')}
        hint={t('setup.relay.linkHint')}
        machine
        value={text()}
        placeholder={t('setup.relay.linkExample')}
        error={wrong() ? t('setup.relay.linkWrong') : undefined}
        onInput={(value) => {
          setText(value);
          setWrong(false);
          setProblem(undefined);
        }}
        onEnter={() => void join()}
      />
      <Show when={asksPassword()}>
        <TextField
          label={t('setup.join.password')}
          hint={t('setup.join.passwordHint')}
          type="secret"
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
    </div>
  );
}
