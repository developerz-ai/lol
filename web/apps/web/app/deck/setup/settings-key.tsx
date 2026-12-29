// The key the relay signs in at the servers with: to look at, to copy, to replace.

import type { JSX } from '@solidjs/web';
import type { Problem } from '@web/protocol';
import { createMemo, createSignal, Show } from 'solid-js';
import { Button } from '../parts/button';
import { TextField } from '../parts/field';
import { Confirm } from '../parts/sheet';
import { useT } from '../parts/text';
import { useToast } from '../parts/toast';
import { Trouble } from '../parts/trouble';
import { useDeck } from '../store/context';
import { problemOf } from '../store/error';
import type { RelayLink } from '../store/types';
import form from './form.module.scss';
import { keyCommand, publicKeyLine } from './key-command';
import { KeyLine } from './key-line';
import { looksPrivate } from './private-key';
import styles from './settings.module.scss';

const DAY = 24 * 60 * 60_000;

export function KeySettings(props: { readonly relay: RelayLink }): JSX.Element {
  const t = useT();
  const deck = useDeck();
  const toast = useToast();
  const [over, setOver] = createSignal<'bring' | 'make' | undefined>();
  const make = async (): Promise<void> => {
    await deck.call(props.relay.id, 'key.make', {});
    toast.say(t('setup.key.made'));
  };
  /** An older relay does it only where it is connected. */
  const makeWords = (): string => {
    const days = props.relay.info()?.oldKeyDays;
    return days === undefined
      ? t('setup.key.makeWords')
      : t('setup.key.makeWordsKept', { count: days });
  };
  return (
    <>
      <Show when={props.relay.key()}>
        {(key) => (
          <section class={styles.group}>
            <p class={form.words}>
              {key().source === 'made' ? t('setup.key.sourceMade') : t('setup.key.sourceBrought')}
            </p>
            <div class={form.part}>
              <h3 class={styles.name}>{t('setup.key.publicIs')}</h3>
              <KeyLine line={publicKeyLine(key().publicKey)} />
              <span class={styles.print}>
                {t('setup.key.fingerprint')} <span class={styles.address}>{key().fingerprint}</span>
              </span>
            </div>
            <div class={form.part}>
              <p class={form.words}>{t('setup.key.command')}</p>
              <KeyLine line={keyCommand(key().publicKey, [])} />
            </div>
          </section>
        )}
      </Show>
      <OldKey relay={props.relay} />
      <section class={styles.group}>
        <Show
          when={over() === 'bring'}
          fallback={
            <div class={form.actions}>
              <Button onClick={() => setOver('bring')}>{t('setup.key.bring')}</Button>
              <Button onClick={() => setOver('make')}>{t('setup.key.make')}</Button>
            </div>
          }
        >
          <Bring relay={props.relay} onClose={() => setOver(undefined)} />
        </Show>
      </section>
      <Show when={over() === 'make'}>
        <Confirm
          title={t('setup.key.makeTitle')}
          action={t('setup.key.make')}
          onConfirm={make}
          onClose={() => setOver(undefined)}
        >
          {makeWords()}
        </Confirm>
      </Show>
    </>
  );
}

/** The servers that have yet to take the new key, while the relay keeps the old one for them. */
function OldKey(props: { readonly relay: RelayLink }): JSX.Element {
  const t = useT();
  const deck = useDeck();
  const [asking, setAsking] = createSignal(false);
  const waiting = createMemo(() =>
    deck.boxIds().flatMap((id) => {
      const box = deck.relayOf(id)?.id === props.relay.id ? deck.box(id) : undefined;
      return box?.oldKeyUntil === undefined ? [] : [{ name: box.name, until: box.oldKeyUntil }];
    }),
  );
  const names = (): string =>
    new Intl.ListFormat(t.locale).format(waiting().map(({ name }) => name));
  const days = (): number =>
    Math.max(1, Math.ceil((Math.max(...waiting().map(({ until }) => until)) - deck.now()) / DAY));
  return (
    <Show when={waiting().length > 0}>
      <section class={styles.group}>
        <p class={form.words}>{t('setup.key.waits', { names: names(), count: days() })}</p>
        <div class={form.actions}>
          <Button onClick={() => setAsking(true)}>{t('setup.key.forget')}</Button>
        </div>
      </section>
      <Show when={asking()}>
        <Confirm
          title={t('setup.key.forgetTitle')}
          action={t('setup.key.forget')}
          onConfirm={() => deck.call(props.relay.id, 'key.forget', {})}
          onClose={() => setAsking(false)}
        >
          {t('setup.key.forgetWords', { names: names() })}
        </Confirm>
      </Show>
    </Show>
  );
}

function Bring(props: { readonly relay: RelayLink; readonly onClose: () => void }): JSX.Element {
  const t = useT();
  const deck = useDeck();
  const toast = useToast();
  const [text, setText] = createSignal('');
  const [passphrase, setPassphrase] = createSignal('');
  const [wrong, setWrong] = createSignal(false);
  const [problem, setProblem] = createSignal<Problem | undefined>();
  const [busy, setBusy] = createSignal(false);
  const use = async (): Promise<void> => {
    setProblem(undefined);
    setWrong(!looksPrivate(text()));
    if (!looksPrivate(text())) return;
    setBusy(true);
    try {
      await deck.call(props.relay.id, 'key.set', {
        privateKey: text(),
        ...(passphrase() === '' ? {} : { passphrase: passphrase() }),
      });
      toast.say(t('setup.key.used'));
      props.onClose();
    } catch (error) {
      setProblem(problemOf(error));
      setBusy(false);
    }
  };
  return (
    <div class={form.form}>
      <p class={form.words}>{t('setup.key.bringWords')}</p>
      <TextField
        autofocus
        label={t('setup.key.private')}
        machine
        rows={6}
        value={text()}
        placeholder={t('setup.key.privateExample')}
        error={wrong() ? t('setup.key.notPrivate') : undefined}
        onInput={(value) => {
          setText(value);
          setWrong(false);
        }}
      />
      <TextField
        label={t('setup.key.passphrase')}
        hint={t('setup.key.passphraseHint')}
        type="secret"
        value={passphrase()}
        onInput={setPassphrase}
        onEnter={() => void use()}
      />
      <Show when={problem()}>{(what) => <Trouble problem={what()} />}</Show>
      <div class={form.actions}>
        <Button kind="primary" busy={busy()} onClick={() => void use()}>
          {t('setup.key.use')}
        </Button>
        <Button kind="quiet" onClick={() => props.onClose()}>
          {t('deck.cancel')}
        </Button>
      </div>
    </div>
  );
}
