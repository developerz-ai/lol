// The relays one is on, and the servers behind each.

import type { JSX } from '@solidjs/web';
import type { Box, KeptKeys } from '@web/protocol';
import { createMemo, createSignal, For, Show } from 'solid-js';
import { EditBox } from '../box/edit-box';
import { useNav } from '../nav/nav';
import { Button } from '../parts/button';
import { TextField } from '../parts/field';
import { Menu, type MenuItem } from '../parts/menu';
import { Confirm, Sheet } from '../parts/sheet';
import { type DeckTranslator, useT } from '../parts/text';
import { useToast } from '../parts/toast';
import { Trouble } from '../parts/trouble';
import { useDeck } from '../store/context';
import type { RelayLink, RelayState } from '../store/types';
import form from './form.module.scss';
import { hostOf } from './join';
import { publicKeyLine } from './key-command';
import { KeyLine } from './key-line';
import { RelayForm, wantsPassword } from './relay-form';
import { addressOf } from './servers';
import styles from './settings.module.scss';

const stateWord = (t: DeckTranslator, state: RelayState): string => t(`setup.relay.state.${state}`);

export function RelaySettings(): JSX.Element {
  const t = useT();
  const deck = useDeck();
  const [adding, setAdding] = createSignal(false);
  /** Of a relay that is off the list by now. */
  const [kept, setKept] = createSignal<readonly KeptKeys[]>([]);
  const names = (): string => new Intl.ListFormat(t.locale).format(kept().map(({ name }) => name));
  const open = (): boolean => adding() || deck.relays().length === 0;
  return (
    <>
      <For each={deck.relays()} keyed={(relay) => relay.id}>
        {(relay) => <Relay relay={relay()} onKept={setKept} />}
      </For>
      <section class={styles.group}>
        <Show
          when={open()}
          fallback={
            <div>
              <Button onClick={() => setAdding(true)}>{t('setup.relay.add')}</Button>
            </div>
          }
        >
          <h3 class={styles.name}>{t('setup.relay.add')}</h3>
          <p class={form.words}>{t('setup.relay.is')}</p>
          <RelayForm onJoined={() => setAdding(false)} />
        </Show>
      </section>
      <Show when={kept().length > 0}>
        <Sheet title={t('setup.relay.keptTitle')} onClose={() => setKept([])}>
          <p class={form.words}>{t('setup.relay.kept', { names: names() })}</p>
          <For each={[...new Set(kept().flatMap(({ keys }) => keys))]}>
            {(key) => <KeyLine line={publicKeyLine(key)} />}
          </For>
        </Sheet>
      </Show>
    </>
  );
}

function Relay(props: {
  readonly relay: RelayLink;
  readonly onKept: (servers: readonly KeptKeys[]) => void;
}): JSX.Element {
  const t = useT();
  const deck = useDeck();
  const nav = useNav();
  const [over, setOver] = createSignal<'rename' | 'leave' | undefined>();
  const boxes = createMemo((): readonly Box[] =>
    deck
      .boxIds()
      .filter((id) => deck.relayOf(id)?.id === props.relay.id)
      .map((id) => deck.box(id))
      .filter((box) => box !== undefined),
  );
  const online = (): boolean => props.relay.state() === 'online';
  return (
    <section class={styles.group}>
      <div class={styles.head}>
        <div class={styles.words}>
          <h3 class={styles.name}>{props.relay.name}</h3>
          <span class={styles.sub}>
            <span class={styles.address}>{hostOf(props.relay.address)}</span>,{' '}
            {stateWord(t, props.relay.state())}
          </span>
        </div>
        <Menu
          label={t('setup.server.menu', { name: props.relay.name })}
          items={[
            { label: t('setup.relay.rename'), onSelect: () => setOver('rename') },
            { label: t('setup.relay.leave'), danger: true, onSelect: () => setOver('leave') },
          ]}
        />
      </div>
      {/* Whatever else is wrong with it stands at the top of every page. */}
      <Show when={wantsPassword(props.relay.why()) && props.relay.why()}>
        {(why) => (
          <Trouble
            problem={why()}
            action={
              <Button onClick={() => nav.go({ at: 'join', address: props.relay.address })}>
                {t('setup.join.button')}
              </Button>
            }
          />
        )}
      </Show>
      <ul class={styles.rows}>
        <For each={boxes()} keyed={(box) => box.id}>
          {(box) => <Server box={box()} online={online()} />}
        </For>
      </ul>
      <Show when={online()}>
        <div>
          <Button small onClick={() => nav.open({ name: 'add-box', relay: props.relay.id })}>
            {t('deck.addServer')}
          </Button>
        </div>
      </Show>
      <Show when={over() === 'rename'}>
        <Rename relay={props.relay} onClose={() => setOver(undefined)} />
      </Show>
      <Show when={over() === 'leave'}>
        <Confirm
          title={t('setup.relay.leaveTitle', { name: props.relay.name })}
          action={t('setup.relay.leave')}
          onConfirm={() => deck.leave(props.relay.id, props.onKept)}
          onClose={() => setOver(undefined)}
        >
          {online() ? t('setup.relay.leaveWords') : t('setup.relay.leaveUnheard')}
        </Confirm>
      </Show>
    </section>
  );
}

function Rename(props: { readonly relay: RelayLink; readonly onClose: () => void }): JSX.Element {
  const t = useT();
  const deck = useDeck();
  const toast = useToast();
  const [name, setName] = createSignal(() => props.relay.name);
  const [busy, setBusy] = createSignal(false);
  const save = async (): Promise<void> => {
    if (busy()) return; // Enter is not locked as the button is
    setBusy(true);
    try {
      await deck.rename(props.relay.id, name().trim() || hostOf(props.relay.address));
      props.onClose();
    } catch (error) {
      toast.fail(error);
      setBusy(false);
    }
  };
  return (
    <Sheet
      title={t('setup.relay.rename')}
      onClose={props.onClose}
      footer={
        <Button kind="primary" busy={busy()} onClick={() => void save()}>
          {t('deck.edit.save')}
        </Button>
      }
    >
      <TextField
        autofocus
        label={t('deck.edit.name')}
        value={name()}
        placeholder={hostOf(props.relay.address)}
        onInput={setName}
        onEnter={() => void save()}
      />
    </Sheet>
  );
}

function Server(props: {
  readonly box: Box;
  /** Whether its relay can be told anything. */
  readonly online: boolean;
}): JSX.Element {
  const t = useT();
  const deck = useDeck();
  const [over, setOver] = createSignal<'edit' | 'remove' | undefined>();
  const remove = () => deck.call(props.box.id, 'box.remove', { box: props.box.id });
  const items = (): readonly MenuItem[] => [
    { label: t('deck.edit.title'), onSelect: () => setOver('edit') },
    { label: t('setup.server.remove'), danger: true, onSelect: () => setOver('remove') },
  ];
  return (
    <li class={styles.row}>
      <span class={styles.words}>
        <span class={styles.name}>{props.box.name}</span>
        <span class={[styles.sub, styles.address] as string[]}>{addressOf(props.box)}</span>
      </span>
      <Show when={props.online}>
        <Menu label={t('setup.server.menu', { name: props.box.name })} items={items()} />
      </Show>
      <Show when={over() === 'edit'}>
        <EditBox box={props.box} onClose={() => setOver(undefined)} />
      </Show>
      <Show when={over() === 'remove'}>
        <Confirm
          title={t('deck.remove.title', { name: props.box.name })}
          action={t('deck.box.remove')}
          onConfirm={remove}
          onClose={() => setOver(undefined)}
        >
          {t('deck.remove.words')}
        </Confirm>
      </Show>
    </li>
  );
}
