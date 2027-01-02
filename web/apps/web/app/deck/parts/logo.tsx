// The mark of lol, as its icon has it. What needs a person is said beside it, in the highlighter.

import type { JSX } from '@solidjs/web';
import { BAR, BARS, FACE, INK, MARK_BOX, MOUTH_SMALL, SMILE } from '../../../shared/mark';
import styles from './logo.module.scss';

export const Logo = (): JSX.Element => (
  <svg class={styles.logo} viewBox={MARK_BOX} fill={SMILE} aria-hidden="true">
    <rect x={BARS[0]} width={BAR.width} height={BAR.height} rx={BAR.rx} />
    <rect x={BARS[1]} width={BAR.width} height={BAR.height} rx={BAR.rx} />
    <circle cx={FACE.cx} cy={FACE.cy} r={FACE.r} />
    <path fill={INK} d={MOUTH_SMALL} />
  </svg>
);
