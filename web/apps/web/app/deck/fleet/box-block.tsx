// One server on the bird's-eye view: how it is, and its tasks.

import type { JSX } from '@solidjs/web';
import { iconPlus } from '@ultimat3/ui/icons/plus';
import { iconTerminal } from '@ultimat3/ui/icons/terminal';
import type { Box } from '@web/protocol';
import { createMemo, createUniqueId, For, Match, onSettled, Show, Switch } from 'solid-js';
import { Alerts } from '../box/alerts';
import { stepWord } from '../box/steps';
import { FoldArrow, Folded, NoArrow } from '../nav/fold';
import { useNav } from '../nav/nav';
import { useOpener } from '../nav/new-terminal';
import { linkOf } from '../nav/place';
import { useSide } from '../nav/side';
import { Button, LinkButton } from '../parts/button';
import { Flag } from '../parts/flag';
import { bytes, duration, percent, share } from '../parts/format';
import { createMedia, ROOMY } from '../parts/media';
import { Meter } from '../parts/meter';
import { takesPlace } from '../parts/state';
import { useT } from '../parts/text';
import { useToast } from '../parts/toast';
import { Trouble } from '../parts/trouble';
import { useDeck } from '../store/context';
import type { DeckId } from '../store/types';
import styles from './box-block.module.scss';
import { SessionRow } from './session-row';

export function BoxBlock(props: { readonly id: DeckId }): JSX.Element {
  const t = useT();
  const deck = useDeck();
  const nav = useNav();
  const opener = useOpener();
  const side = useSide();
  const roomy = createMedia(ROOMY);
  const tasksId = createUniqueId();
  /** Where there is no sidebar this page is it, and folds as it does. */
  const isShut = (): boolean => !roomy() && sessions().length > 0 && side.isShut(props.id);
  const box = createMemo(() => deck.box(props.id));
  onSettled(() => deck.watch(props.id));
  const sessions = createMemo(() => deck.sessionIds(props.id));
  const busy = (): number =>
    sessions().filter((id) => {
      const session = deck.session(id);
      return session !== undefined && takesPlace(session);
    }).length;
  return (
    <Show when={box()}>
      {(one) => (
        <li class={[styles.block, { [styles.shut ?? '']: isShut() }] as string[]}>
          <div class={styles.box}>
            <div class={styles.head}>
              <Show when={!roomy()}>
                <Show when={sessions().length > 0} fallback={<NoArrow />}>
                  <FoldArrow id={props.id} controls={tasksId} />
                </Show>
              </Show>
              <h2 class={styles.name}>
                <a class={styles.link} href={linkOf({ at: 'box', box: props.id })}>
                  <Flag of={one().country} />
                  {one().name}
                </a>
              </h2>
              <Show when={one().state === 'connecting'}>
                <span class={styles.dim}>{t('deck.box.connecting')}</span>
              </Show>
              <Show when={isShut()}>
                <Folded id={props.id} />
              </Show>
            </div>
            <Switch
              fallback={
                <Show when={!isShut()}>
                  <Meters id={props.id} />
                </Show>
              }
            >
              <Match when={one().state === 'offline' || one().state === 'refused'}>
                <Offline box={one()} />
              </Match>
              <Match when={one().state === 'setup'}>
                <p class={styles.dim}>{stepWord(t, one())}</p>
              </Match>
            </Switch>
            <Alerts id={props.id} />
          </div>
          <div class={styles.tasks} id={tasksId} hidden={isShut()}>
            <ul class={styles.list}>
              <For each={sessions()}>{(id) => <SessionRow id={id} />}</For>
            </ul>
            <Show when={one().state === 'online'}>
              <div class={styles.free}>
                <Button
                  small
                  kind="quiet"
                  icon={iconPlus}
                  onClick={() => nav.open({ name: 'start', box: props.id })}
                >
                  {t('deck.newTask')}
                </Button>
                <Button
                  small
                  kind="quiet"
                  icon={iconTerminal}
                  busy={opener.opening() === props.id}
                  onClick={() => opener.open(props.id)}
                >
                  {t('deck.terminal')}
                </Button>
                <Show when={busy() >= one().limit}>
                  <span class={styles.dim}>{t('deck.box.full')}</span>
                </Show>
              </div>
            </Show>
          </div>
        </li>
      )}
    </Show>
  );
}

function Meters(props: { readonly id: DeckId }): JSX.Element {
  const t = useT();
  const deck = useDeck();
  const vitals = createMemo(() => deck.vitals(props.id));
  const old = (): boolean => deck.relayOf(props.id)?.state() !== 'online';
  return (
    <div class={[styles.meters, { [styles.old ?? '']: old() }] as string[]}>
      <Meter
        label={t('deck.meter.cpu')}
        value={vitals()?.cpu ?? null}
        text={percentOr(t.locale, vitals()?.cpu)}
        level="calm"
      />
      <Meter
        label={t('deck.meter.memory')}
        value={partOf(vitals()?.mem)}
        text={percentOr(t.locale, partOf(vitals()?.mem))}
        title={ofAll(t.locale, vitals()?.mem)}
      />
      <Meter
        label={t('deck.meter.disk')}
        value={partOf(vitals()?.disk)}
        text={percentOr(t.locale, partOf(vitals()?.disk))}
        title={ofAll(t.locale, vitals()?.disk)}
      />
    </div>
  );
}

type Used = { readonly used: number; readonly total: number };

const partOf = (meter: Used | undefined): number | null =>
  meter === undefined ? null : share(meter);

const percentOr = (locale: string, value: number | null | undefined): string =>
  value === null || value === undefined ? '–' : percent(locale, value);

const ofAll = (locale: string, meter: Used | undefined): string | undefined =>
  meter === undefined ? undefined : `${bytes(locale, meter.used)} / ${bytes(locale, meter.total)}`;

function Offline(props: { readonly box: Box }): JSX.Element {
  const t = useT();
  const deck = useDeck();
  const toast = useToast();
  const seen = (): string | undefined => {
    const at = deck.vitals(props.box.id)?.at;
    return at === undefined ? undefined : duration(t.locale, (deck.now() - at) / 1000);
  };
  return (
    <div class={styles.offline}>
      <Trouble
        inline
        problem={props.box.why ?? { code: 'offline', message: t('deck.box.noAnswer') }}
      />
      <div class={styles.free}>
        <Show
          when={props.box.state === 'offline'}
          fallback={
            <LinkButton small href={linkOf({ at: 'box', box: props.box.id })}>
              {t('deck.box.letIn')}
            </LinkButton>
          }
        >
          <Button
            small
            onClick={() =>
              void deck
                .call(props.box.id, 'box.reconnect', { box: props.box.id })
                .catch((error: unknown) => toast.fail(error))
            }
          >
            {t('deck.retry')}
          </Button>
        </Show>
        <Show when={props.box.why === undefined ? seen() : undefined}>
          {(time) => <span class={styles.dim}>{t('deck.box.seen', { time: time() })}</span>}
        </Show>
      </div>
    </div>
  );
}
