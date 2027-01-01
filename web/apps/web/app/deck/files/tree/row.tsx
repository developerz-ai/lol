// One file or folder in the tree: its sign, its name in git's colour, and at the end how much of it
// is not as it was. A folder has the arrow alone: a second sign beside it says the same again.

import type { JSX } from '@solidjs/web';
import { Icon } from '@ultimat3/ui';
import { iconChevronDown } from '@ultimat3/ui/icons/chevron-down';
import { iconChevronRight } from '@ultimat3/ui/icons/chevron-right';
import { iconEllipsis } from '@ultimat3/ui/icons/ellipsis';
import { iconX } from '@ultimat3/ui/icons/x';
import { createMemo, Show, untrack } from 'solid-js';
import { type DeckTranslator, useT } from '../../parts/text';
import { equal } from '../../session/equal';
import { FileIcon } from '../file-icon';
import { shownName } from '../paths';
import type { Arrival } from './arrivals';
import type { Point } from './pop-menu';
import type { Item } from './rows';
import styles from './tree.module.scss';

/** Colours are not for everybody, so what they say is under the pointer too, and read out. */
const markWords = (t: DeckTranslator, { mark, change }: Item): string | undefined => {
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

const countsOf = (item: Item): Counts | undefined => {
  if (item.kind === 'dir') {
    const inside = item.isOpen ? undefined : item.mark?.inside;
    return inside === undefined ? undefined : { inside };
  }
  const { added, removed } = item.change ?? {};
  if (!added && !removed) return undefined;
  return { added: added ? `+${added}` : undefined, removed: removed ? `−${removed}` : undefined };
};

export interface RowProps {
  readonly item: Item;
  readonly ref: (row: HTMLElement) => void;
  readonly onPress: () => void;
  readonly onTwice: () => void;
  readonly onKeyDown: (event: KeyboardEvent) => void;
  readonly onFocus: () => void;
  readonly onMenu: (at: Point) => void;
}

export function TreeLine(props: RowProps): JSX.Element {
  const t = useT();
  const isDir = untrack(() => props.item.kind) === 'dir';
  const counts = createMemo(() => countsOf(props.item), { equals: equal });
  const under = (element: Element): Point => {
    const { left, bottom } = element.getBoundingClientRect();
    return { x: left, y: bottom };
  };
  // A row and not a button in one: a tree holds rows alone, and its menu is a part of the row.
  return (
    // biome-ignore lint/a11y/useFocusableInteractive: it is, by `tabindex`, as Solid spells it
    <div
      ref={(element) => props.ref(element)}
      role="treeitem"
      class={[styles.line, styles.row] as string[]}
      style={{ '--level': `${props.item.level}` }}
      data-path={props.item.path}
      data-state={props.item.change?.isConflict === true ? 'conflict' : props.item.mark?.state}
      data-gone={props.item.isGone ? 'true' : undefined}
      // Its own, or it would be called by what its button says as well.
      aria-label={props.item.name}
      title={markWords(t, props.item)}
      // Which row that is another says: see `one` in `tree.tsx`.
      tabindex={-1}
      aria-selected="false"
      aria-level={props.item.level + 1}
      aria-posinset={props.item.at}
      aria-setsize={props.item.of}
      aria-expanded={isDir ? (props.item.isOpen ? 'true' : 'false') : undefined}
      onClick={() => props.onPress()}
      onDblClick={() => props.onTwice()}
      onFocus={() => props.onFocus()}
      onKeyDown={(event) => {
        if (event.target === event.currentTarget) props.onKeyDown(event);
      }}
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
      <button
        type="button"
        class={styles.dots}
        tabindex={-1}
        title={t('tree.menu', { name: props.item.name })}
        aria-label={t('tree.menu', { name: props.item.name })}
        onClick={(event) => {
          // Not for the row it is in.
          event.stopPropagation();
          props.onMenu(under(event.currentTarget));
        }}
        onDblClick={(event) => event.stopPropagation()}
      >
        <Icon glyph={iconEllipsis} />
      </button>
    </div>
  );
}

/** A file on its way here: how much of it is there, and the way to give it up. */
export function ArrivalLine(props: {
  readonly of: Arrival;
  readonly level: number;
  readonly onGiveUp: (id: number) => void;
}): JSX.Element {
  const t = useT();
  const name = untrack(() => shownName(`/${props.of.name}`));
  const part = (): number =>
    props.of.size === 0 ? 0 : Math.floor((props.of.sent() / props.of.size) * 100);
  return (
    // biome-ignore lint/a11y/useFocusableInteractive: it is no file yet; its button has the keys
    <div
      class={[styles.line, styles.row, styles.arrival] as string[]}
      role="treeitem"
      aria-level={props.level + 1}
      aria-label={`${name}, ${t('tree.sent', { part: part() })}`}
      style={{ '--level': `${props.level}` }}
    >
      <FileIcon name={name} />
      <span class={styles.name}>{name}</span>
      <span class={styles.part}>{t('tree.sent', { part: part() })}</span>
      <button
        type="button"
        class={styles.dots}
        title={t('tree.giveUp', { name })}
        aria-label={t('tree.giveUp', { name })}
        onClick={() => props.onGiveUp(props.of.id)}
      >
        <Icon glyph={iconX} />
      </button>
    </div>
  );
}
