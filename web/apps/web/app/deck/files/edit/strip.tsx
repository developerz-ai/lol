// The whole file as a narrow strip at its right edge, with what has changed in it: one sees how much
// there is and where, and a press goes there. For a hand; a keyboard has F7 and the marks themselves.

import type { JSX } from '@solidjs/web';
import { For } from 'solid-js';
import { useT } from '../../parts/text';
import { type Hunk, markOf } from '../diff/hunks';
import styles from './gutter.module.scss';

/** Which of these is nearest to a line; they are in order. */
export const nearest = (hunks: readonly Hunk[], line: number): number => {
  const off = ({ now: [from, to] }: Hunk): number =>
    line < from ? from - line : Math.max(0, line - to);
  return hunks.reduce((best, hunk, at) => {
    const least = hunks[best];
    return least !== undefined && off(hunk) < off(least) ? at : best;
  }, 0);
};

export function Strip(props: {
  readonly hunks: readonly Hunk[];
  /** Lines of the file. */
  readonly total: number;
  readonly onGo: (hunk: Hunk) => void;
}): JSX.Element {
  const t = useT();
  return (
    <button
      type="button"
      class={styles.strip}
      tabindex={-1}
      aria-label={t('edit.strip')}
      style={{ '--total': `${props.total}` }}
      onClick={(event) => {
        const { top, height } = event.currentTarget.getBoundingClientRect();
        const line = ((event.clientY - top) / (height || 1)) * props.total;
        const hunk = props.hunks[nearest(props.hunks, line)];
        if (hunk !== undefined) props.onGo(hunk);
      }}
    >
      <For each={props.hunks} keyed={false}>
        {(hunk) => (
          <span
            class={styles.spot}
            data-kind={markOf(hunk()).kind}
            style={{
              '--at': `${(hunk().now[0] / props.total) * 100}%`,
              '--of': `${((hunk().now[1] - hunk().now[0]) / props.total) * 100}%`,
            }}
          />
        )}
      </For>
    </button>
  );
}
