// The logo as the pages before the sign-in wear it: this is where the smile may be yellow.
import { cx } from '@ultimat3/ui';
import { useT } from '@web/i18n';
import { BAR, BARS, FACE, INK, MARK_BOX, MOUTH, MOUTH_SHUT, SMILE } from '../shared/mark';
import styles from './mark.module.scss';

/** `laughs`: the mouth opens once, for somebody who comes in. `shut`: something is not there. */
export type Mood = 'open' | 'laughs' | 'shut';

interface MarkProps {
  readonly mood: Mood;
  readonly class?: string | undefined;
}

export function Mark(props: MarkProps) {
  const t = useT();
  return (
    <svg
      class={cx(styles.mark, props.mood === 'laughs' && styles.laughs, props.class)}
      viewBox={MARK_BOX}
      fill={SMILE}
      role="img"
      aria-label={t('hub.home.logo')}
      width="56"
      height="44"
    >
      <rect x={BARS[0]} width={BAR.width} height={BAR.height} rx={BAR.rx} />
      <rect x={BARS[1]} width={BAR.width} height={BAR.height} rx={BAR.rx} />
      <circle cx={FACE.cx} cy={FACE.cy} r={FACE.r} />
      <path class={styles.mouth} fill={INK} d={props.mood === 'shut' ? MOUTH_SHUT : MOUTH} />
    </svg>
  );
}
