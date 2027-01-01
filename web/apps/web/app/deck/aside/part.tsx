// A part of the right sidebar under its name, folded away by whoever does not need it: that is kept.

import type { JSX } from '@solidjs/web';
import { Icon } from '@ultimat3/ui';
import { iconChevronRight } from '@ultimat3/ui/icons/chevron-right';
import { createUniqueId, Show } from 'solid-js';
import { useSide } from '../nav/side';
import styles from './part.module.scss';

export type PartName = 'changes' | 'goal' | 'todo' | 'prs' | 'agents' | 'server' | 'facts';

export function Part(props: {
  /** What is kept when it is folded. */
  readonly part: PartName;
  readonly name: string;
  /** How many, beside the name. */
  readonly count?: string | undefined;
  /** At the other end of the line, also when the rest is folded. */
  readonly note?: JSX.Element | undefined;
  readonly children: JSX.Element;
}): JSX.Element {
  const { right } = useSide();
  const id = createUniqueId();
  const isFolded = (): boolean => right.isFolded(props.part);
  return (
    <section class={styles.part}>
      <div class={styles.head}>
        <h2 class={styles.title}>
          <button
            type="button"
            class={styles.name}
            aria-expanded={isFolded() ? 'false' : 'true'}
            aria-controls={id}
            onClick={() => right.fold(props.part, !isFolded())}
          >
            <span class={styles.words}>{props.name}</span>
            <Show when={props.count}>{(count) => <span class={styles.count}>{count()}</span>}</Show>
            <Icon
              glyph={iconChevronRight}
              class={[styles.arrow, !isFolded() && styles.open].filter(Boolean).join(' ')}
            />
          </button>
        </h2>
        <span class={styles.note}>{props.note}</span>
      </div>
      <div id={id} hidden={isFolded()}>
        <Show when={!isFolded()}>{props.children}</Show>
      </div>
    </section>
  );
}
