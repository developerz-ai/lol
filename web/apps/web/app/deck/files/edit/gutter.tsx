// What is not as the last commit has it, at the numbers of the lines: a bar beside what is new or
// changed, a wedge where something is gone. A press shows what stood there; where nothing did, the
// colour says it all.

import type { JSX } from '@solidjs/web';
import { iconX } from '@ultimat3/ui/icons/x';
import { createEffect, createMemo, createSignal, For, onSettled, Show } from 'solid-js';
import { IconButton } from '../../parts/button';
import { useT } from '../../parts/text';
import { Wide } from '../../parts/wide';
import { CopyButton } from '../../session/copy-button';
import { type Hunk, linesOf, markOf } from '../diff/hunks';
import type { LanguageName } from '../languages';
import { type PaintedLine, repaint } from '../paint';
import { piecesOf } from '../pieces';
import styles from './gutter.module.scss';

/** More of the old lines than these come without their colours: they are an element for each word. */
const MOST_PAINTED = 400;

export interface GutterProps {
  readonly hunks: readonly Hunk[];
  /** The text of the last commit. */
  readonly was: string;
  readonly language: LanguageName | undefined;
  /** The one that is looked at, by its place among them. */
  readonly open: number | undefined;
  readonly onOpen: (at: number | undefined) => void;
  /** The keys go back to the text. */
  readonly onLeave: () => void;
}

export function Gutter(props: GutterProps): JSX.Element {
  const t = useT();
  let list: HTMLElement | undefined;
  /** One of them is reached with Tab, the others from there with the arrows. */
  const stops = createMemo(() =>
    props.hunks.flatMap((hunk, at) => (markOf(hunk).kind === 'added' ? [] : [at])),
  );
  const [reached, setReached] = createSignal(0);
  const last = (): number | undefined => stops().findLast((at) => at <= reached()) ?? stops()[0];
  const painted = createMemo(() => repaint(props.was, props.language).lines, { lazy: true });
  const nameOf = (hunk: Hunk): string => {
    const { kind, lines } = markOf(hunk);
    return t(`edit.mark.${kind}`, { line: lines[0] + 1 });
  };
  const goOn = (at: number, step: number): void => {
    const next = stops().indexOf(at) + step;
    const hunk = stops()[next];
    if (hunk === undefined) return;
    setReached(hunk);
    list?.querySelectorAll('button')[next]?.focus();
  };
  const press = (event: KeyboardEvent, at: number): void => {
    const step = { ArrowUp: -1, ArrowDown: 1 }[event.key];
    if (step !== undefined) goOn(at, step);
    else if (event.key === 'Escape') props.onLeave();
    else return;
    event.preventDefault();
    event.stopPropagation();
  };
  const shown = (): Hunk | undefined =>
    props.open === undefined || !stops().includes(props.open) ? undefined : props.hunks[props.open];
  return (
    <div class={styles.gutter}>
      <ul
        ref={(element) => {
          list = element;
        }}
        class={styles.marks}
        aria-label={t('edit.marks')}
      >
        <For each={props.hunks} keyed={false}>
          {(hunk, at) => (
            <li
              style={{
                '--at': `${hunk().now[0]}`,
                '--of': `${hunk().now[1] - hunk().now[0]}`,
              }}
            >
              <Show
                when={markOf(hunk()).kind !== 'added'}
                fallback={
                  <span
                    class={styles.mark}
                    data-kind="added"
                    data-here={props.open === at ? 'true' : undefined}
                  >
                    <span class={styles.words}>{nameOf(hunk())}</span>
                  </span>
                }
              >
                <button
                  ref={(element) => {
                    element.addEventListener('keydown', (event) => press(event, at));
                  }}
                  type="button"
                  class={styles.mark}
                  data-kind={markOf(hunk()).kind}
                  title={nameOf(hunk())}
                  aria-label={nameOf(hunk())}
                  aria-expanded={props.open === at ? 'true' : 'false'}
                  tabindex={last() === at ? 0 : -1}
                  onFocus={() => setReached(at)}
                  onClick={() => props.onOpen(props.open === at ? undefined : at)}
                />
              </Show>
            </li>
          )}
        </For>
      </ul>
      <Show when={shown()}>
        {(hunk) => (
          <Before
            hunk={hunk()}
            name={nameOf(hunk())}
            was={props.was}
            painted={painted}
            onClose={() => props.onOpen(undefined)}
            onLeave={props.onLeave}
          />
        )}
      </Show>
    </div>
  );
}

/** The lines that stood there, under the ones that do now. */
function Before(props: {
  readonly hunk: Hunk;
  readonly name: string;
  readonly was: string;
  readonly painted: () => readonly PaintedLine[];
  readonly onClose: () => void;
  readonly onLeave: () => void;
}): JSX.Element {
  const t = useT();
  const from = (): number => props.hunk.was[0];
  const lines = createMemo(() => linesOf(props.was).slice(...props.hunk.was));
  /** Who had the keys gets them back: the mark that was pressed, or the text. */
  const before = document.activeElement as HTMLElement | null;
  let panel: HTMLElement | undefined;
  const close = (): void => {
    props.onClose();
    if (before?.isConnected === true && before !== document.body) before.focus();
    else props.onLeave();
  };
  onSettled(() => panel?.focus({ preventScroll: true }));
  // Not when the same one has moved, as an agent writes above it: somebody may be elsewhere by then.
  const isAt = createMemo(() => props.hunk.was.join());
  createEffect(isAt, () => {
    panel?.scrollIntoView?.({ block: 'nearest', inline: 'nearest' });
  });
  return (
    <section
      ref={(element) => {
        panel = element;
        element.addEventListener('keydown', (event) => {
          if (event.key !== 'Escape') return;
          event.preventDefault();
          event.stopPropagation();
          close();
        });
      }}
      class={styles.before}
      style={{ '--at': `${props.hunk.now[1]}` }}
      aria-label={props.name}
      tabindex="-1"
    >
      <header class={styles.head}>
        <span class={styles.title}>{t('edit.before')}</span>
        <CopyButton text={lines().join('\n')} />
        <IconButton small icon={iconX} label={t('deck.close')} onClick={close} />
      </header>
      <Wide class={styles.lines} name={t('edit.before')}>
        {lines().length > MOST_PAINTED
          ? lines().join('\n')
          : props
              .painted()
              .slice(from(), from() + lines().length)
              .map((line, n) => [n === 0 ? '' : '\n', piecesOf(line)])}
      </Wide>
    </section>
  );
}
