// The mark of lol. Its face is yellow only while something needs a person: on this page yellow
// says nothing else.

import type { JSX } from '@solidjs/web';
import { BAR, BARS, FACE, INK, MARK_BOX, MOUTH_SMALL, SMILE } from '../../../shared/mark';
import styles from './logo.module.scss';

export const Logo = (props: { readonly lit: boolean }): JSX.Element => (
  <svg class={styles.logo} viewBox={MARK_BOX} aria-hidden="true">
    <rect x={BARS[0]} width={BAR.width} height={BAR.height} rx={BAR.rx} />
    <rect x={BARS[1]} width={BAR.width} height={BAR.height} rx={BAR.rx} />
    <circle cx={FACE.cx} cy={FACE.cy} r={FACE.r} fill={props.lit ? SMILE : 'currentcolor'} />
    <path class={props.lit ? undefined : styles.open} fill={INK} d={MOUTH_SMALL} />
  </svg>
);
