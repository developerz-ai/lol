// The vital signs of a server beside each other.

import type { JSX } from '@solidjs/web';
import type { Sample } from '@web/protocol';
import { createMemo } from 'solid-js';
import { bytes, decimal, percent, rate, share } from '../parts/format';
import { useT } from '../parts/text';
import { useDeck } from '../store/context';
import type { DeckId } from '../store/types';
import { topOf } from './history';
import { Vital } from './vital';
import styles from './vitals.module.scss';

/** A quiet network does not look like a storm: its scale ends no lower. */
const LEAST_RATE = 64 * 1024;

const traffic = (sample: Sample): number => sample.rx + sample.tx;

export function Vitals(props: {
  readonly id: DeckId;
  readonly cores: number | undefined;
  /** It does not answer: these are the last ones. */
  readonly old: boolean;
}): JSX.Element {
  const t = useT();
  const deck = useDeck();
  const vitals = createMemo(() => deck.vitals(props.id));
  const samples = createMemo(() => deck.history(props.id));
  const load = (): string | undefined => {
    const [now] = vitals()?.load ?? [];
    if (now === undefined) return undefined;
    return props.cores === undefined
      ? t('deck.vital.load', { load: decimal(t.locale, now) })
      : t('deck.vital.loadOf', { load: decimal(t.locale, now), cores: props.cores });
  };
  return (
    <div class={[styles.vitals, { [styles.old ?? '']: props.old }] as string[]}>
      <Vital
        label={t('deck.vital.cpu')}
        now={percent(t.locale, vitals()?.cpu ?? 0)}
        note={load()}
        samples={samples()}
        pick={(sample) => sample.cpu}
        write={(value) => percent(t.locale, value)}
        most={100}
      />
      <Vital
        label={t('deck.vital.memory')}
        now={percent(t.locale, share(vitals()?.mem ?? { used: 0, total: 0 }))}
        note={t('deck.vital.of', {
          used: bytes(t.locale, vitals()?.mem.used ?? 0),
          total: bytes(t.locale, vitals()?.mem.total ?? 0),
        })}
        samples={samples()}
        pick={(sample) => sample.mem}
        write={(value) => percent(t.locale, value)}
        most={100}
      />
      <Vital
        label={t('deck.vital.network')}
        now={rate(t.locale, (vitals()?.net.rx ?? 0) + (vitals()?.net.tx ?? 0))}
        note={t('deck.vital.inOut', {
          in: rate(t.locale, vitals()?.net.rx ?? 0),
          out: rate(t.locale, vitals()?.net.tx ?? 0),
        })}
        samples={samples()}
        pick={traffic}
        write={(value) => rate(t.locale, value)}
        most={topOf(samples(), traffic, LEAST_RATE)}
      />
    </div>
  );
}
