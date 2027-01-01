// The panes of the tab in front, side by side and one above the other, and the lines between them.
// All panes of a page lie flat in one list, each put where its tree says: whatever is split, closed
// or dragged, no other pane is made anew, and what a terminal shows stays.

import type { JSX } from '@solidjs/web';
import { createMemo, For, untrack } from 'solid-js';
import { useT } from '../parts/text';
import type { PaneId } from './desk';
import type { DeskState } from './desk-state';
import styles from './panes.module.scss';
import { type Line, type Pane, panesOf, placed, type Room } from './split';

export interface PanesProps {
  readonly desk: DeskState;
  /** One pane at a time: a narrow window, where each of them is a tab. */
  readonly single: boolean;
  /** What the tab in front is called. */
  readonly label: string;
  readonly name: (pane: PaneId) => string;
  readonly children: (pane: PaneId, is: PaneIs) => JSX.Element;
}

export interface PaneIs {
  shown(): boolean;
  focused(): boolean;
}

const WHOLE: Room = { x: 0, y: 0, w: 1, h: 1 };

const percent = (share: number): string => `${share * 100}%`;

/** Below this a pane shows nothing one could read. */
const LEAST = { row: 160, column: 80 } as const;
/** An arrow key moves a line by this. */
const STEP = 0.02;

export function Panes(props: PanesProps): JSX.Element {
  let frame: HTMLDivElement | undefined;
  const front = (): PaneId | undefined => props.desk.front();
  const layout = createMemo(() => {
    const tab = props.desk.tab();
    if (tab === undefined) return { panes: [], lines: [] };
    if (!props.single) return placed(tab);
    const pane = front();
    return { panes: pane === undefined ? [] : [{ pane, room: WHOLE }], lines: [] };
  });
  const rooms = createMemo(() => new Map(layout().panes.map(({ pane, room }) => [pane, room])));
  /** Every pane that was to be seen once, and still is there. */
  const opened = createMemo((before: readonly Pane[] = []): readonly Pane[] => {
    const there = new Set(props.desk.tabs().flatMap(panesOf));
    return [...new Set([...before, ...rooms().keys()])].filter((pane) => there.has(pane));
  });
  const isSplit = (): boolean => rooms().size > 1;

  const drag = (line: Line, share: number, done: boolean): void => {
    const box = frame?.getBoundingClientRect();
    const isRow = line.way === 'row';
    const length = isRow ? line.room.w * (box?.width ?? 0) : line.room.h * (box?.height ?? 0);
    const least = length > 0 ? Math.min(0.5, LEAST[line.way] / length) : 0;
    props.desk.drag(line.path, Math.min(1 - least, Math.max(least, share)), done);
  };
  /** Where between the two ends of its halves the pointer is. */
  const shareAt = ({ way, room }: Line, event: PointerEvent): number => {
    const box = frame?.getBoundingClientRect();
    if (box === undefined) return 0.5;
    return way === 'row'
      ? ((event.clientX - box.left) / box.width - room.x) / room.w
      : ((event.clientY - box.top) / box.height - room.y) / room.h;
  };

  return (
    <div
      class={styles.panes}
      role="tabpanel"
      aria-label={props.label}
      ref={(el) => {
        frame = el;
      }}
    >
      <For each={opened()}>
        {(pane) => {
          const room = (): Room | undefined => rooms().get(pane);
          const is: PaneIs = {
            shown: () => room() !== undefined,
            focused: () => front() === pane,
          };
          const enter = (): void => {
            if (!is.focused()) props.desk.enter(pane);
          };
          return (
            <section
              class={[styles.pane, { [styles.front ?? '']: isSplit() && is.focused() }] as string[]}
              aria-label={props.name(pane)}
              data-pane={pane}
              // With nothing beside it the page scrolls it, where the window is low (DESIGN.md).
              data-flows={pane === 'agent' && !isSplit() ? 'true' : undefined}
              hidden={!is.shown()}
              style={{
                '--x': percent(room()?.x ?? 0),
                '--y': percent(room()?.y ?? 0),
                '--w': percent(room()?.w ?? 1),
                '--h': percent(room()?.h ?? 1),
              }}
              onPointerDown={enter}
              onFocusIn={enter}
            >
              {/* Once: a pane is not made anew because something around it changed. */}
              {untrack(() => props.children(pane, is))}
            </section>
          );
        }}
      </For>
      <For each={layout().lines} keyed={(line) => line.path}>
        {(line) => (
          <Divider
            line={line()}
            onDrag={(at, done) => drag(line(), at, done)}
            at={(event) => shareAt(line(), event)}
          />
        )}
      </For>
    </div>
  );
}

function Divider(props: {
  readonly line: Line;
  readonly at: (event: PointerEvent) => number;
  readonly onDrag: (share: number, done: boolean) => void;
}): JSX.Element {
  const t = useT();
  let held = false;
  const isRow = (): boolean => props.line.way === 'row';
  const drop = (event: PointerEvent): void => {
    if (!held) return;
    held = false;
    props.onDrag(props.at(event), true);
  };
  return (
    // biome-ignore lint/a11y/useSemanticElements: an <hr> takes no focus; this is the window splitter
    <div
      class={[styles.line, isRow() ? styles.beside : styles.below] as string[]}
      role="separator"
      tabindex={0}
      aria-label={t('term.panes.line')}
      aria-orientation={isRow() ? 'vertical' : 'horizontal'}
      aria-valuemin={0}
      aria-valuemax={100}
      aria-valuenow={Math.round(props.line.at * 100)}
      style={{
        '--x': percent(props.line.room.x + (isRow() ? props.line.room.w * props.line.at : 0)),
        '--y': percent(props.line.room.y + (isRow() ? 0 : props.line.room.h * props.line.at)),
        '--w': percent(props.line.room.w),
        '--h': percent(props.line.room.h),
      }}
      onPointerDown={(event) => {
        if (event.button !== 0) return;
        held = true;
        // The hand may run ahead of it, over a terminal or out of the window.
        event.currentTarget.setPointerCapture(event.pointerId);
      }}
      onPointerMove={(event) => {
        if (held) props.onDrag(props.at(event), false);
      }}
      onPointerUp={drop}
      onPointerCancel={drop}
      onDblClick={() => props.onDrag(0.5, true)}
      onKeyDown={(event) => {
        const keys = isRow() ? ['ArrowLeft', 'ArrowRight'] : ['ArrowUp', 'ArrowDown'];
        const step = [-STEP, STEP][keys.indexOf(event.key)];
        if (step === undefined || event.altKey) return;
        event.preventDefault();
        props.onDrag(props.line.at + step, true);
      }}
    />
  );
}
