// One vital sign: its name, the figure now, and the line that led there. Under a pointer the
// figure is the one of that moment.

import type { JSX } from '@solidjs/web';
import type { Sample } from '@web/protocol';
import { createMemo, createSignal, Show } from 'solid-js';
import { duration } from '../parts/format';
import { useT } from '../parts/text';
import { useDeck } from '../store/context';
import { linePath, partAt, sampleAt, spanOf } from './history';
import styles from './vital.module.scss';

export interface VitalProps {
  readonly label: string;
  /** As it is now. */
  readonly now: string;
  /** Of what, beside the figure. */
  readonly note?: string | undefined;
  readonly samples: readonly Sample[];
  readonly pick: (sample: Sample) => number;
  readonly write: (value: number) => string;
  /** The value at the top of the box. */
  readonly most: number;
}

export function Vital(props: VitalProps): JSX.Element {
  const t = useT();
  const deck = useDeck();
  const [at, setAt] = createSignal<Sample | undefined>(undefined);
  const path = createMemo(() => linePath(props.samples, props.pick, props.most));
  const point = (event: PointerEvent & { readonly currentTarget: Element }): void => {
    const box = event.currentTarget.getBoundingClientRect();
    if (box.width > 0) setAt(sampleAt(props.samples, (event.clientX - box.left) / box.width));
  };
  const figure = (): string => {
    const sample = at();
    return sample === undefined ? props.now : props.write(props.pick(sample));
  };
  const note = (): string | undefined => {
    const sample = at();
    return sample === undefined
      ? props.note
      : t('deck.ago', { time: duration(t.locale, (deck.now() - sample.at) / 1000) });
  };
  const spanText = (): string => {
    const span = spanOf(props.samples);
    if (span === undefined) return '';
    return t('deck.vital.span', { time: duration(t.locale, (span.to - span.from) / 1000) });
  };
  return (
    <div class={styles.vital}>
      <div class={styles.words}>
        <span class={styles.label}>{props.label}</span>
        <span class={styles.figure}>{figure()}</span>
        <span class={styles.note}>{note()}</span>
      </div>
      <div
        class={styles.plot}
        title={spanText()}
        onPointerMove={point}
        onPointerLeave={() => setAt(undefined)}
      >
        <svg
          class={styles.line}
          viewBox="0 0 100 100"
          preserveAspectRatio="none"
          aria-hidden="true"
        >
          <path d={path()} />
        </svg>
        <Show when={at()}>
          {(sample) => (
            <span
              class={styles.cross}
              style={{ '--part': String(partAt(props.samples, sample())) }}
            />
          )}
        </Show>
      </div>
    </div>
  );
}
