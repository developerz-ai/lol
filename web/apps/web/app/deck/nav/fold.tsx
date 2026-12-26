// A server folded to its row, in the sidebar and on a phone's page of all servers: the arrow, and in
// short what it hides.
import type { JSX } from '@solidjs/web';
import { Icon } from '@ultimat3/ui';
import { iconChevronRight } from '@ultimat3/ui/icons/chevron-right';
import { createMemo, Show } from 'solid-js';
import { isRunning, needsYou } from '../parts/state';
import { useT } from '../parts/text';
import { useDeck } from '../store/context';
import type { DeckId } from '../store/types';
import styles from './fold.module.scss';
import { useSide } from './side';

/** `controls`: the element that it hides. */
export function FoldArrow(props: { readonly id: DeckId; readonly controls: string }): JSX.Element {
  const t = useT();
  const deck = useDeck();
  const side = useSide();
  const isShut = (): boolean => side.isShut(props.id);
  const name = (): string => deck.box(props.id)?.name ?? '';
  return (
    <button
      type="button"
      class={[styles.fold, { [styles.open ?? '']: !isShut() }] as string[]}
      aria-label={t(isShut() ? 'deck.side.show' : 'deck.side.hide', { name: name() })}
      aria-expanded={isShut() ? 'false' : 'true'}
      aria-controls={props.controls}
      onClick={() => side.shut(props.id, !isShut())}
    >
      <Icon glyph={iconChevronRight} />
    </button>
  );
}

/** Whether one of its tasks waits for a person, and how many run. */
export function Folded(props: { readonly id: DeckId }): JSX.Element {
  const t = useT();
  const deck = useDeck();
  const tasks = createMemo(() =>
    deck
      .sessionIds(props.id)
      .map((id) => deck.session(id))
      .filter((one) => one?.kind === 'lol'),
  );
  const runs = (): number => tasks().filter((one) => one !== undefined && isRunning(one)).length;
  return (
    <>
      <Show when={tasks().some((one) => one !== undefined && needsYou(one))}>
        <span class={styles.dab} title={t('deck.needs.title')} />
      </Show>
      <Show when={runs() > 0}>
        <span class={styles.runs}>{t('deck.side.runs', { count: runs() })}</span>
      </Show>
    </>
  );
}
