// One file or folder in the tree: its sign, its name in git's colour, and at the end how much of it
// is not as it was. A folder has the arrow alone: a second sign beside it says the same again.

import type { JSX } from '@solidjs/web';
import { Icon } from '@ultimat3/ui';
import { iconChevronDown } from '@ultimat3/ui/icons/chevron-down';
import { iconChevronRight } from '@ultimat3/ui/icons/chevron-right';
import { iconEllipsis } from '@ultimat3/ui/icons/ellipsis';
import type { ChangedFile } from '@web/protocol';
import { createMemo, Show, untrack } from 'solid-js';
import { type DeckTranslator, useT } from '../../parts/text';
import { FileIcon } from '../file-icon';
import type { Point } from './pop-menu';
import type { Item } from './rows';
import styles from './tree.module.scss';

/** Colours are not for everybody, so what they say is under the pointer too, and read out. */
const markWords = (
  t: DeckTranslator,
  { mark }: Item,
  change: ChangedFile | undefined,
): string | undefined => {
  if (mark === undefined) return undefined;
  if (change?.isConflict === true) return t('tree.conflict');
  if (mark.inside === undefined) return t(`tree.${mark.state}`);
  const words = mark.state === 'new' ? 'tree.newInside' : 'tree.changedInside';
  return t(words, { count: mark.inside });
};

/** Drawn by the sheet: it is not in the name, and `title` has it in words. */
interface Counts {
  /** Lines that came and went since the last commit: `+12`, `−3`. */
  readonly added?: string | undefined;
  readonly removed?: string | undefined;
  /** How many in a folder that is closed. */
  readonly inside?: number | undefined;
}

const countsOf = (item: Item, change: ChangedFile | undefined): Counts | undefined => {
  if (item.kind === 'dir') {
    const inside = item.isOpen ? undefined : item.mark?.inside;
    return inside === undefined ? undefined : { inside };
  }
  const { added, removed } = change ?? {};
  if (!added && !removed) return undefined;
  return { added: added ? `+${added}` : undefined, removed: removed ? `−${removed}` : undefined };
};

export interface RowProps {
  readonly item: Item;
  readonly change: ChangedFile | undefined;
  /** The one of the tree that Tab leads to. */
  readonly isStop: boolean;
  /** Its file is in front. */
  readonly isShown: boolean;
  /** What is dragged would go into this folder. */
  readonly isLanding: boolean;
  readonly ref: (button: HTMLElement) => void;
  readonly onPress: () => void;
  readonly onTwice: () => void;
  readonly onKeyDown: (event: KeyboardEvent) => void;
  readonly onFocus: () => void;
  readonly onMenu: (at: Point) => void;
}

export function TreeLine(props: RowProps): JSX.Element {
  const t = useT();
  const isDir = untrack(() => props.item.kind) === 'dir';
  const counts = createMemo(() => countsOf(props.item, props.change));
  const under = (element: Element): Point => {
    const { left, bottom } = element.getBoundingClientRect();
    return { x: left, y: bottom };
  };
  return (
    <div
      class={styles.line}
      style={{ '--level': `${props.item.level}` }}
      data-path={props.item.top}
      data-landing={props.isLanding ? 'true' : undefined}
      role="none"
    >
      <button
        ref={(element) => props.ref(element)}
        type="button"
        role="treeitem"
        class={styles.row}
        data-state={props.change?.isConflict === true ? 'conflict' : props.item.mark?.state}
        data-gone={props.item.isGone ? 'true' : undefined}
        title={markWords(t, props.item, props.change)}
        tabindex={props.isStop ? 0 : -1}
        aria-level={props.item.level + 1}
        aria-posinset={props.item.at}
        aria-setsize={props.item.of}
        aria-expanded={isDir ? (props.item.isOpen ? 'true' : 'false') : undefined}
        aria-selected={props.isShown ? 'true' : 'false'}
        onClick={() => props.onPress()}
        onDblClick={() => props.onTwice()}
        onFocus={() => props.onFocus()}
        onKeyDown={(event) => props.onKeyDown(event)}
        onContextMenu={(event) => {
          event.preventDefault();
          // By a key it comes from nowhere in particular.
          const { clientX: x, clientY: y, currentTarget } = event;
          const { left, right, top, bottom } = currentTarget.getBoundingClientRect();
          const isOnIt = x > left && x < right && y > top && y < bottom;
          props.onMenu(isOnIt ? { x, y } : under(currentTarget));
        }}
      >
        <Show when={isDir} fallback={<FileIcon name={untrack(() => props.item.name)} />}>
          <span class={styles.fold} aria-hidden="true">
            <Icon glyph={props.item.isOpen ? iconChevronDown : iconChevronRight} />
          </span>
        </Show>
        <span class={styles.name}>{props.item.name}</span>
        <Show when={counts()}>
          {(it) => (
            <span
              class={styles.counts}
              data-added={it().added}
              data-removed={it().removed}
              data-inside={it().inside}
            />
          )}
        </Show>
      </button>
      <button
        type="button"
        class={styles.dots}
        tabindex={-1}
        title={t('tree.menu', { name: props.item.name })}
        aria-label={t('tree.menu', { name: props.item.name })}
        onClick={(event) => props.onMenu(under(event.currentTarget))}
      >
        <Icon glyph={iconEllipsis} />
      </button>
    </div>
  );
}
