// Three ways to a file beside it: by its folder, by what is changed, by a word in it.

import type { JSX } from '@solidjs/web';
import { Icon, type IconGlyph } from '@ultimat3/ui';
import { iconFolderTree } from '@ultimat3/ui/icons/folder-tree';
import { iconGitCompare } from '@ultimat3/ui/icons/git-compare';
import { iconSearch } from '@ultimat3/ui/icons/search';
import { For, Show } from 'solid-js';
import type { FilesSide } from '../../nav/place';
import { type KeyOf, withKey } from '../../parts/keys-of';
import { tabStep } from '../../parts/tab-step';
import { useT } from '../../parts/text';
import styles from './side.module.scss';

const WAYS: readonly (readonly [FilesSide, IconGlyph, KeyOf])[] = [
  ['tree', iconFolderTree, 'tree'],
  ['changes', iconGitCompare, 'changes'],
  ['search', iconSearch, 'findInFiles'],
];

export function SideWays(props: {
  /** Of each, and of what they show. */
  readonly id: string;
  readonly side: FilesSide;
  /** How many files are not as they were. */
  readonly changed: number;
  readonly onSide: (side: FilesSide) => void;
}): JSX.Element {
  const t = useT();
  let list: HTMLElement | undefined;
  const step = (event: KeyboardEvent): void => {
    const at = WAYS.findIndex(([side]) => side === props.side);
    const next = tabStep(event.key, at, WAYS.length);
    const way = next === undefined ? undefined : WAYS[next]?.[0];
    if (next === undefined || way === undefined) return;
    event.preventDefault();
    props.onSide(way);
    list?.querySelectorAll<HTMLElement>('[role="tab"]')[next]?.focus();
  };
  return (
    <div
      ref={(element) => {
        list = element;
      }}
      class={styles.ways}
      role="tablist"
      aria-label={t('tree.ways')}
    >
      <For each={WAYS}>
        {([side, icon, keys]) => (
          <button
            type="button"
            role="tab"
            id={`${props.id}-${side}`}
            class={styles.way}
            title={withKey(t(`tree.way.${side}`), keys)}
            aria-selected={props.side === side ? 'true' : 'false'}
            aria-controls={props.side === side ? `${props.id}-side` : undefined}
            tabindex={props.side === side ? 0 : -1}
            onClick={() => props.onSide(side)}
            onKeyDown={step}
          >
            <Icon glyph={icon} />
            <span class={styles.word}>{t(`tree.way.${side}`)}</span>
            <Show when={side === 'changes' && props.changed > 0}>
              <span class={styles.count}>{props.changed}</span>
            </Show>
          </button>
        )}
      </For>
    </div>
  );
}
