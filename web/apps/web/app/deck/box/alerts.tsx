// What hurts on a server, in words, with the button that helps.

import type { JSX } from '@solidjs/web';
import type { Alert, Vitals } from '@web/protocol';
import { createMemo, createSignal, For, Show } from 'solid-js';
import { Button } from '../parts/button';
import { bytes, decimal, duration } from '../parts/format';
import { type DeckTranslator, useT } from '../parts/text';
import { useToast } from '../parts/toast';
import { useDeck } from '../store/context';
import type { Deck, DeckId } from '../store/types';
import styles from './alerts.module.scss';

const left = (
  meter: { readonly used: number; readonly total: number } | undefined,
): number | undefined =>
  meter === undefined || meter.total === 0 ? undefined : meter.total - meter.used;

/** Without a name nobody knows why either. */
const OOM = {
  bad: 'deck.alert.oom',
  warn: 'deck.alert.oomOwn',
  plain: 'deck.alert.oomPlain',
} as const;

const alertWords = (
  t: DeckTranslator,
  alert: Alert,
  vitals: Vitals | undefined,
  now: number,
): string => {
  switch (alert.kind) {
    case 'disk': {
      const free = left(vitals?.disk);
      if (free === undefined) return t('deck.alert.disk');
      return t(alert.level === 'bad' ? 'deck.alert.diskFree' : 'deck.alert.diskHigh', {
        free: bytes(t.locale, free),
      });
    }
    case 'memory': {
      const free = left(vitals?.mem);
      return free === undefined
        ? t('deck.alert.memoryPlain')
        : t('deck.alert.memory', { free: bytes(t.locale, free) });
    }
    case 'load':
      return t('deck.alert.load', { load: decimal(t.locale, Number(alert.value)) });
    case 'oom':
      return t(OOM[alert.value === '' ? 'plain' : alert.level], {
        name: String(alert.value),
        time: duration(t.locale, (now - alert.at) / 1000),
      });
  }
};

/** All that was found goes, old logs and crash dumps too, as somebody pressed it; answers how many bytes that was. */
const freeSpace = async (deck: Deck, box: DeckId): Promise<number> => {
  const found = await deck.call(box, 'box.reclaim', { box });
  if (found.length === 0) return 0;
  const { freed } = await deck.call(box, 'box.clean', { box, ids: found.map((one) => one.id) });
  return freed;
};

export function FreeSpace(props: { readonly id: DeckId }): JSX.Element {
  const t = useT();
  const deck = useDeck();
  const toast = useToast();
  const [busy, setBusy] = createSignal(false);
  const known = (): number =>
    (deck.box(props.id)?.care.reclaim ?? []).reduce((sum, one) => sum + one.bytes, 0);
  const free = async (): Promise<void> => {
    setBusy(true);
    try {
      const freed = await freeSpace(deck, props.id);
      const name = deck.box(props.id)?.name ?? '';
      toast.say(
        freed === 0
          ? t('deck.free.nothing', { name })
          : t('deck.free.done', { name, size: bytes(t.locale, freed) }),
      );
    } catch (error) {
      toast.fail(error);
    }
    setBusy(false);
  };
  return (
    <Button small busy={busy()} title={t('deck.free.what')} onClick={() => void free()}>
      {known() > 0 ? t('deck.free.size', { size: bytes(t.locale, known()) }) : t('deck.free.label')}
    </Button>
  );
}

export function Alerts(props: { readonly id: DeckId }): JSX.Element {
  const t = useT();
  const deck = useDeck();
  const alerts = createMemo((): readonly Alert[] => {
    const box = deck.box(props.id);
    return box?.state === 'online' ? box.care.alerts : [];
  });
  return (
    <For each={alerts()} keyed={(alert) => alert.kind}>
      {(alert) => (
        <div class={[styles.alert, { [styles.bad ?? '']: alert().level === 'bad' }] as string[]}>
          <span>{alertWords(t, alert(), deck.vitals(props.id), deck.now())}</span>
          <Show when={alert().kind === 'disk'}>
            <FreeSpace id={props.id} />
          </Show>
        </div>
      )}
    </For>
  );
}
