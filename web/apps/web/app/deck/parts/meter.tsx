// How much of something is used, or done. The number says it; the bar is for the glance, so it is
// hidden from a screen reader.

import type { JSX } from '@solidjs/web';
import { Meter as KitMeter } from '@ultimat3/ui';
import { type Level, levelOf } from './level';
import styles from './meter.module.scss';

interface BarProps {
  /** 0 to 100; `null`: nobody can say. */
  readonly value: number | null;
  readonly level?: Level | undefined;
  /** Work that goes on, not a machine's use: in ink, and a little thicker. */
  readonly work?: boolean | undefined;
}

/** The kit's, in the deck's three levels. */
export const Bar = (props: BarProps): JSX.Element => (
  <KitMeter
    value={props.value ?? 0}
    max={100}
    tone={props.level === 'bad' ? 'danger' : 'neutral'}
    class={[
      styles.bar,
      props.work === true && styles.work,
      props.work !== true && (props.level ?? 'calm') === 'calm' && styles.calm,
    ]
      .filter(Boolean)
      .join(' ')}
  />
);

export interface MeterProps {
  /** `cpu`, `mem`, `disk`. */
  readonly label: string;
  readonly value: number | null;
  /** What is written beside the label: `34%`, `23GB free`. */
  readonly text: string;
  /** Load does not hurt a CPU: it says so itself. */
  readonly level?: Level | undefined;
  readonly title?: string | undefined;
}

export function Meter(props: MeterProps): JSX.Element {
  const level = (): Level => props.level ?? levelOf(props.value);
  return (
    <div class={[styles.meter, styles[level()]] as string[]} title={props.title}>
      <span class={styles.label}>{props.label}</span>
      <span class={styles.text}>{props.text}</span>
      <Bar value={props.value} level={level()} />
    </div>
  );
}
