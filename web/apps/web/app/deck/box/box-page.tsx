// One server: how it is doing, what works on it, and the few things to do with it.

import type { JSX } from '@solidjs/web';
import { iconPlus } from '@ultimat3/ui/icons/plus';
import { iconTerminal } from '@ultimat3/ui/icons/terminal';
import type { Box } from '@web/protocol';
import { createMemo, createSignal, For, Loading, onSettled, Show } from 'solid-js';
import { SessionRow } from '../fleet/session-row';
import { useNav } from '../nav/nav';
import { addressOf } from '../parts/address';
import { Button } from '../parts/button';
import { Empty } from '../parts/empty';
import { PageHeader } from '../parts/header';
import { ahead, part } from '../parts/later';
import { Menu } from '../parts/menu';
import { Confirm } from '../parts/sheet';
import { useT } from '../parts/text';
import { useToast } from '../parts/toast';
import { Trouble } from '../parts/trouble';
import { useDeck } from '../store/context';
import { quiet } from '../store/relay';
import type { DeckId } from '../store/types';
import { Alerts } from './alerts';
import styles from './box-page.module.scss';
import { DiskCare, Facts, Processes } from './details';
import { SetupSteps } from './setup-steps';
import { isUnfinished } from './steps';
import { Vitals } from './vitals';

/** Rare: the way in for a server that takes neither key nor password. */
const LetIn = part(() => import('../setup/let-in'), 'LetIn');

const EditBox = part(() => import('./edit-box'), 'EditBox');

export function BoxPage(props: { readonly id: DeckId }): JSX.Element {
  const t = useT();
  const deck = useDeck();
  const box = createMemo(() => deck.box(props.id));
  onSettled(() => {
    // An old relay does not know it: the lines then begin now.
    void deck.loadHistory(props.id).catch(quiet);
    return deck.watch(props.id);
  });
  return (
    <Show
      when={box()}
      fallback={
        <>
          <PageHeader title={t('deck.fleet.title')} />
          <div class={styles.page}>
            <Empty title={deck.ready() ? t('deck.box.gone') : t('deck.fleet.connecting')} />
          </div>
        </>
      }
    >
      {(one) => <Page box={one()} />}
    </Show>
  );
}

function Page(props: { readonly box: Box }): JSX.Element {
  const t = useT();
  const deck = useDeck();
  const nav = useNav();
  const toast = useToast();
  ahead(EditBox);
  const [over, setOver] = createSignal<'edit' | 'remove' | undefined>(undefined);
  const [busy, setBusy] = createSignal(false);
  const online = (): boolean => props.box.state === 'online';

  const tell = (work: Promise<unknown>): void => void work.catch((error) => toast.fail(error));
  const terminal = async (): Promise<void> => {
    setBusy(true);
    try {
      const shell = await deck.call(props.box.id, 'session.start', {
        box: props.box.id,
        dir: '~',
        kind: 'shell',
      });
      nav.go({ at: 'session', session: shell.id, tab: 'term' });
    } catch (error) {
      toast.fail(error);
      setBusy(false);
    }
  };
  const remove = async (): Promise<void> => {
    await deck.call(props.box.id, 'box.remove', { box: props.box.id });
    nav.go({ at: 'fleet' }, { replace: true });
  };

  return (
    <>
      <PageHeader
        title={props.box.name}
        sub={<span class={styles.host}>{addressOf(props.box)}</span>}
        actions={
          <>
            <Show when={online()}>
              <Button icon={iconTerminal} busy={busy()} onClick={() => void terminal()}>
                {t('deck.newTerminal')}
              </Button>
              <span class={styles.wideOnly}>
                <Button
                  icon={iconPlus}
                  onClick={() => nav.open({ name: 'start', box: props.box.id })}
                >
                  {t('deck.newTask')}
                </Button>
              </span>
            </Show>
            <Menu
              label={t('deck.box.menu')}
              items={[
                { label: t('deck.edit.title'), onSelect: () => setOver('edit') },
                {
                  label: t('deck.box.setupAgain'),
                  disabled: !online(),
                  onSelect: () => tell(deck.call(props.box.id, 'box.setup', { box: props.box.id })),
                },
                {
                  label: t('deck.box.remove'),
                  danger: true,
                  onSelect: () => setOver('remove'),
                },
              ]}
            />
          </>
        }
      />
      <div class={styles.page}>
        <Show when={props.box.state === 'refused'}>
          <div class={styles.narrow}>
            <Loading>
              <LetIn box={props.box} onNo={() => setOver('remove')} />
            </Loading>
          </div>
        </Show>
        <Show when={props.box.state === 'offline'}>
          <Trouble
            problem={props.box.why ?? { code: 'offline', message: t('deck.box.noAnswer') }}
            action={
              <Button
                onClick={() =>
                  tell(deck.call(props.box.id, 'box.reconnect', { box: props.box.id }))
                }
              >
                {t('deck.retry')}
              </Button>
            }
          />
        </Show>
        <Alerts id={props.box.id} />
        <Show when={props.box.state === 'setup' || isUnfinished(props.box.setup)}>
          <section class={styles.part}>
            <h2 class={styles.title}>{t('deck.box.setup')}</h2>
            <SetupSteps id={props.box.id} steps={props.box.setup} />
          </section>
        </Show>
        <Show when={deck.vitals(props.box.id)}>
          <Vitals id={props.box.id} cores={props.box.facts?.cores} old={!online()} />
        </Show>
        <div class={styles.columns}>
          <Tasks box={props.box} />
          <div class={styles.side}>
            <DiskCare box={props.box} />
            <Processes id={props.box.id} />
            <Show when={props.box.facts}>
              {(facts) => <Facts facts={facts()} limit={props.box.limit} />}
            </Show>
          </div>
        </div>
      </div>
      <Show when={over() === 'edit'}>
        <Loading>
          <EditBox box={props.box} onClose={() => setOver(undefined)} />
        </Loading>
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
    </>
  );
}

function Tasks(props: { readonly box: Box }): JSX.Element {
  const t = useT();
  const deck = useDeck();
  const nav = useNav();
  const ids = createMemo(() => deck.sessionIds(props.box.id));
  return (
    <section class={styles.part}>
      <h2 class={styles.title}>{t('deck.tasks')}</h2>
      <ul class={styles.list}>
        <For each={ids()} fallback={<li class={styles.none}>{t('deck.box.nothing')}</li>}>
          {(id) => <SessionRow id={id} />}
        </For>
      </ul>
      <Show when={props.box.state === 'online'}>
        <div class={styles.more}>
          <Button
            small
            kind="quiet"
            icon={iconPlus}
            onClick={() => nav.open({ name: 'start', box: props.box.id })}
          >
            {t('deck.newTask')}
          </Button>
        </div>
      </Show>
    </section>
  );
}
