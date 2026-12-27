// How a server does, in one line of a page's head: what is used, in percent and in bytes, and what
// processor it has. Memory or a disk that runs full is red, and the disk offers a way out: builds
// and old worktrees fill one sooner than people think of it.

import type { JSX } from '@solidjs/web';
import type { Vitals } from '@web/protocol';
import { createMemo, Show } from 'solid-js';
import { useNav } from '../nav/nav';
import { useDeck } from '../store/context';
import type { DeckId } from '../store/types';
import { cpuName, cpuSize } from './cpu';
import { bytes, percent, share } from './format';
import { levelOf } from './level';
import styles from './server-now.module.scss';
import { useT } from './text';

interface Used {
  readonly used: number;
  readonly total: number;
}

export function ServerNow(props: { readonly box: DeckId }): JSX.Element {
  const t = useT();
  const deck = useDeck();
  const nav = useNav();
  const now = createMemo((): Vitals | undefined =>
    deck.box(props.box)?.state === 'online' ? deck.vitals(props.box) : undefined,
  );
  const cpu = createMemo(() => deck.box(props.box)?.facts?.cpu);
  /** In full, also where there is no room for it. */
  const about = (): string | undefined => {
    const one = cpu();
    return one === undefined ? undefined : `${one.model} · ${cpuSize(t, one)}`;
  };
  const isFull = (part: Used): boolean => levelOf(share(part)) === 'bad';
  const Used = (used: { readonly label: string; readonly of: Used }): JSX.Element => (
    <>
      <span class={styles.label}>{used.label}</span> {percent(t.locale, share(used.of))}{' '}
      <span class={styles.bytes}>
        {bytes(t.locale, used.of.used)}/{bytes(t.locale, used.of.total)}
      </span>
    </>
  );
  return (
    <Show when={now()}>
      {(vitals) => (
        <span class={styles.now}>
          <span class={styles.one} title={about()}>
            <span class={styles.label}>{t('deck.meter.cpu')}</span>{' '}
            {percent(t.locale, vitals().cpu)}
            <Show when={cpu()}>
              {(one) => (
                <span class={styles.machine}>
                  {' '}
                  {cpuName(one().model)} · {cpuSize(t, one())}
                </span>
              )}
            </Show>
          </span>
          <span class={[styles.one, { [styles.bad ?? '']: isFull(vitals().mem) }] as string[]}>
            <Used label={t('deck.meter.memory')} of={vitals().mem} />
          </span>
          <Show
            when={isFull(vitals().disk)}
            fallback={
              <span class={styles.one}>
                <Used label={t('deck.meter.disk')} of={vitals().disk} />
              </span>
            }
          >
            <button
              type="button"
              class={[styles.one, styles.full] as string[]}
              title={t('deck.disk.nearlyFull')}
              onClick={() =>
                nav.open({ name: 'start', box: props.box, text: t('deck.disk.cleanGoal') })
              }
            >
              <Used label={t('deck.meter.disk')} of={vitals().disk} />
            </button>
          </Show>
        </span>
      )}
    </Show>
  );
}
