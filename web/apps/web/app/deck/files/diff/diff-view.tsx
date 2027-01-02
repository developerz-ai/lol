// What is another in a text than it was, in its colours: one below the other, or side by side. The
// text may change while somebody looks at it: what they read stays where it is.

import type { JSX } from '@solidjs/web';
import { iconArrowDown } from '@ultimat3/ui/icons/arrow-down';
import { iconArrowUp } from '@ultimat3/ui/icons/arrow-up';
import { iconColumns2 } from '@ultimat3/ui/icons/columns-2';
import { createEffect, createMemo, createSignal, For, onSettled, Show, untrack } from 'solid-js';
import { IconButton } from '../../parts/button';
import { useT } from '../../parts/text';
import type { LanguageName } from '../languages';
import { paint, repaint } from '../paint';
import styles from './diff.module.scss';
import { type Deeds, PartView, type Texts } from './diff-rows';
import { hunksOf, type Lines, linesOf } from './hunks';
import { createNear } from './near';
import { groupsOf, partsOf } from './rows';
import { isSideBySide, keepSideBySide } from './sides';
import { createSpot } from './spot';
import { STEP, type Way, wayOf } from './step-key';

export interface DiffViewProps {
  readonly was: string;
  readonly now: string;
  readonly language: LanguageName | undefined;
  /** What a screen reader calls it. */
  readonly label: string;
  /** What scrolls, and takes the keys. */
  readonly ref: (element: HTMLElement) => void;
  /** To this line of the text now, counted from 1. */
  readonly onLine?: ((line: number) => void) | undefined;
  /** It begins at its last change: they come from the file after it. */
  readonly isBack?: boolean | undefined;
  /** The next change was asked for after the last one, or the one before the first. */
  readonly onEnd?: ((way: Way) => void) | undefined;
}

/** From here on two columns have room for the lines most people write. */
const ROOMY_REM = 56;

export function DiffView(props: DiffViewProps): JSX.Element {
  const t = useT();
  // Told again, the same text changes nothing: what was unfolded stays so.
  const wasText = createMemo(() => props.was);
  const nowText = createMemo(() => props.now);
  const was = createMemo(() => linesOf(wasText()));
  const now = createMemo(() => linesOf(nowText()));
  const hunks = createMemo(() => hunksOf(wasText(), nowText()));
  const paintedWas = createMemo(() => paint(wasText(), props.language));
  const paintedNow = createMemo((before: ReturnType<typeof repaint> | undefined) =>
    repaint(nowText(), props.language, before),
  );
  /** Not known until it is on the page: nothing is drawn in one column to be drawn anew in two. */
  const [isRoomy, setRoomy] = createSignal<boolean>();
  const [wants, setWants] = createSignal(isSideBySide(() => localStorage));
  /** The other text is empty: there is nothing to stand beside it, and nothing between to fold. */
  const isOne = (): boolean => wasText() === '' || nowText() === '';
  const isWide = createMemo(() => isRoomy() === true && wants() && !isOne());
  /** Lines of the text before that were unfolded. With another one they are other lines. */
  const [opened, setOpened] = createSignal<readonly Lines[]>(() => {
    wasText();
    return [];
  });
  const parts = createMemo(() =>
    isRoomy() === undefined
      ? []
      : partsOf({
          was: was(),
          now: now(),
          hunks: hunks(),
          opened: opened(),
          isWide: isWide(),
        }),
  );
  const groups = createMemo(() => groupsOf(parts()));
  const near = createNear();
  const spot = createSpot(hunks);
  const texts: Texts = {
    was: { lines: was, painted: paintedWas, isCut: () => !wasText().endsWith('\n') },
    now: { lines: now, painted: () => paintedNow().lines, isCut: () => !nowText().endsWith('\n') },
    isWide,
    isOne,
    digits: createMemo(() => `${Math.max(was().length, now().length)}`.length),
    near,
  };

  let view: HTMLElement | undefined;
  /** What was pressed is gone by then, and with it the focus: the keys go on here. */
  const takeKeys = (): void => view?.focus({ preventScroll: true });
  const step = (way: Way): void => {
    if (!spot.step(way)) props.onEnd?.(way);
  };
  const deeds: Deeds = {
    get onLine() {
      return props.onLine;
    },
    onOpen: (lines) => {
      setOpened((before) => [...before, lines]);
      takeKeys();
    },
    at: spot.at,
  };

  onSettled(() => {
    if (view === undefined) return;
    const element = view;
    const measure = (): void => {
      const rem = Number.parseFloat(getComputedStyle(document.documentElement).fontSize) || 16;
      setRoomy(element.clientWidth >= ROOMY_REM * rem);
    };
    measure();
    const sizes = new ResizeObserver(measure);
    sizes.observe(element);
    const forget = near.within(element);
    return () => {
      sizes.disconnect();
      forget();
    };
  });
  // It begins at its first change, and with other columns at the one somebody was at.
  createEffect(
    () => (parts().length === 0 || hunks().length === 0 ? undefined : isWide()),
    (layout) =>
      spot.begin(
        layout,
        untrack(() => props.isBack),
      ),
  );
  createEffect(
    () => {
      parts();
      return spot.hold();
    },
    (letGo) => letGo(),
  );

  const [side, setSide] = createSignal<string>();
  return (
    <div
      class={styles.view}
      ref={(root) => {
        root.addEventListener('keydown', (event) => {
          const way = wayOf(event);
          if (way === undefined) return;
          event.preventDefault();
          step(way);
        });
      }}
    >
      <div class={styles.bar}>
        <IconButton
          small
          icon={iconArrowUp}
          label={t('diff.previous')}
          keys="previousChange"
          onClick={() => step(-1)}
        />
        <IconButton
          small
          icon={iconArrowDown}
          label={t('diff.next')}
          keys="nextChange"
          onClick={() => step(1)}
        />
        <span class={styles.count} role="status">
          <Show when={hunks().length > 0}>
            {spot.current() === undefined
              ? t('diff.count', { count: hunks().length })
              : t('diff.at', { n: (spot.current() ?? 0) + 1, count: hunks().length })}
          </Show>
        </span>
        <Show when={isRoomy() === true && !isOne()}>
          <IconButton
            small
            icon={iconColumns2}
            label={t('diff.sides')}
            pressed={wants()}
            onClick={() => {
              keepSideBySide(() => localStorage, !wants());
              setWants(!wants());
            }}
          />
        </Show>
      </div>
      {/* A key scrolls what has the focus. */}
      <section
        ref={(element) => {
          view = element;
          spot.within(element);
          element.addEventListener(STEP, (event) => step((event as CustomEvent<Way>).detail));
          props.ref(element);
        }}
        class={styles.scroller}
        style={{ '--digits': `${texts.digits()}`, '--numbers': isWide() || isOne() ? '1' : '2' }}
        tabindex="0"
        data-text
        aria-label={props.label}
        data-marking={side()}
        onScroll={() => spot.look()}
        // Only one of two columns is marked, and copied, by a hand that is pulled over both.
        onPointerDown={(event) => {
          const line = (event.target as Element).closest('[data-side]');
          setSide(isWide() ? (line?.getAttribute('data-side') ?? undefined) : undefined);
        }}
      >
        <Show when={wasText() !== nowText()} fallback={<p class={styles.none}>{t('diff.none')}</p>}>
          <For each={groups()} keyed={(group) => group.key}>
            {(group) => (
              <div class={styles.group} style={{ '--lines': `${group().lines}` }} data-group>
                <For each={group().parts} keyed={(part) => part.key}>
                  {(part) => (
                    <PartView
                      texts={texts}
                      deeds={deeds}
                      part={part()}
                      name={(hunk) =>
                        t('diff.name', { n: (spot.place(hunk) ?? 0) + 1, count: hunks().length })
                      }
                      // Where there is only one, a line beside all of it says nothing.
                      isCurrent={(hunk) =>
                        hunks().length > 1 && spot.current() === spot.place(hunk)
                      }
                    />
                  )}
                </For>
              </div>
            )}
          </For>
        </Show>
      </section>
    </div>
  );
}
