// New servers: where they are, and how the relay gets in the first time.

import type { JSX } from '@solidjs/web';
import type { Problem } from '@web/protocol';
import { createMemo, createSignal, For, onCleanup, Show } from 'solid-js';
import { Button } from '../parts/button';
import { Choice, type Option, TextField } from '../parts/field';
import { useT } from '../parts/text';
import { useToast } from '../parts/toast';
import { Trouble } from '../parts/trouble';
import { useDeck } from '../store/context';
import { problemOf } from '../store/error';
import type { DeckId, RelayLink } from '../store/types';
import styles from './form.module.scss';
import { keyCommand } from './key-command';
import { KeyLine } from './key-line';
import { createOwnKey, OwnKey } from './own-key';
import { addressOf, readServers, type Server, unknownOf } from './servers';

type How = 'password' | 'key' | 'own';

export function ServerForm(props: {
  readonly relay: RelayLink;
  readonly autofocus?: boolean | undefined;
  readonly onAdded: (boxes: readonly DeckId[]) => void;
}): JSX.Element {
  const t = useT();
  const deck = useDeck();
  const [text, setText] = createSignal('');
  // Somebody who brought a key has it on the servers already.
  const [how, setHow] = createSignal<How>(() =>
    props.relay.key()?.source === 'brought' ? 'key' : 'password',
  );
  const [password, setPassword] = createSignal('');
  const own = createOwnKey();
  /** Shown once somebody pressed the button: nobody is told off while typing. */
  const [checked, setChecked] = createSignal(false);
  const [problems, setProblems] = createSignal<readonly Problem[]>([]);
  const [busy, setBusy] = createSignal(false);
  const toast = useToast();
  let gone = false;
  onCleanup(() => {
    gone = true;
  });

  const brought = (): boolean => props.relay.key()?.source === 'brought';
  const ways = createMemo((): readonly Option<How>[] => [
    { value: 'password', label: t('setup.server.byPassword') },
    ...(brought()
      ? [{ value: 'key', label: t('setup.server.byBrought') } as const]
      : ([
          { value: 'key', label: t('setup.server.byKey') },
          { value: 'own', label: t('setup.server.byOwn') },
        ] as const)),
  ]);

  const read = createMemo(() => readServers(text()));
  const known = createMemo((): readonly Server[] =>
    deck
      .boxIds()
      .filter((id) => deck.relayOf(id)?.id === props.relay.id)
      .map((id) => deck.box(id))
      .filter((box) => box !== undefined),
  );
  const fresh = createMemo(() => unknownOf(read().servers, known()));
  const twice = (): readonly Server[] =>
    read().servers.filter((server) => !fresh().includes(server));

  const addressError = (): string | undefined => {
    const [wrong] = read().wrong;
    if (wrong !== undefined && checked()) return t('setup.server.wrong', { text: wrong });
    if (fresh().length > 0) return undefined;
    if (twice().length > 0) {
      return t('setup.server.exists', { names: twice().map(addressOf).join(', ') });
    }
    return checked() ? t('setup.server.missing') : undefined;
  };
  const passwordError = (): string | undefined =>
    checked() && how() === 'password' && password() === ''
      ? t('setup.server.passwordMissing')
      : undefined;

  const add = async (): Promise<void> => {
    if (busy()) return; // Enter is not locked as the button is
    setChecked(true);
    setProblems([]);
    const lacksKey = how() === 'own' && !own.check();
    if (read().wrong.length > 0 || fresh().length === 0) return;
    if (how() === 'password' && password() === '') return;
    if (lacksKey) return;
    setBusy(true);
    const servers = fresh();
    const secret = how() === 'password' ? password() : undefined;
    const relay = props.relay.id;
    const added: DeckId[] = [];
    const failed: unknown[] = [];
    try {
      if (how() === 'own') {
        await deck.call(relay, 'key.set', own.input());
      }
      for (const server of servers) {
        try {
          const box = await deck.call(
            relay,
            'box.add',
            secret === undefined ? server : { ...server, password: secret },
          );
          added.push(box.id);
        } catch (error) {
          failed.push(error);
        }
      }
    } catch (error) {
      failed.push(error);
    }
    if (gone) {
      // Whoever went on meanwhile stays where they are, and hears of it there.
      for (const error of failed) toast.fail(error);
      const names = added.map((id) => deck.box(id)?.name ?? id).join(', ');
      if (added.length > 0) toast.say(t('setup.server.added', { names }));
      return;
    }
    setBusy(false);
    setProblems(failed.map(problemOf));
    if (added.length === 0) return;
    setChecked(false);
    setPassword('');
    own.clear();
    if (failed.length === 0) setText('');
    props.onAdded(added);
  };

  return (
    <div class={styles.form}>
      <TextField
        label={t('deck.fleet.title')}
        hint={t('setup.server.labelHint')}
        machine
        rows={2}
        autofocus={props.autofocus}
        value={text()}
        placeholder={t('setup.server.labelExample')}
        error={addressError()}
        onInput={(value) => {
          setText(value);
          setChecked(false);
        }}
      />
      <Choice label={t('setup.server.how')} value={how()} options={ways()} onChange={setHow} />
      <Show when={how() === 'password'}>
        <TextField
          label={t('setup.server.password')}
          hint={
            fresh().length > 1 ? t('setup.server.passwordHintMany') : t('setup.server.passwordHint')
          }
          type="secret"
          value={password()}
          error={passwordError()}
          onInput={setPassword}
          onEnter={() => void add()}
        />
      </Show>
      <Show when={how() === 'key' && props.relay.key()}>
        {(key) => (
          <div class={styles.part}>
            <p class={styles.words}>
              {brought() ? t('setup.server.byBroughtWords') : t('setup.server.byKeyWords')}
            </p>
            <KeyLine line={keyCommand(key().publicKey, fresh())} />
          </div>
        )}
      </Show>
      <Show when={how() === 'own'}>
        <OwnKey of={own} rows={4} />
      </Show>
      <For each={problems()}>{(problem) => <Trouble problem={problem} />}</For>
      <div class={styles.actions}>
        <Button kind="primary" busy={busy()} onClick={() => void add()}>
          {fresh().length > 1
            ? t('setup.server.addMany', { count: fresh().length })
            : t('deck.addServer')}
        </Button>
      </div>
    </div>
  );
}
