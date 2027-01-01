// A server folded to its row, in the sidebar and on a phone's page of all servers: the arrow, and in
// short what it hides.
import type { JSX } from '@solidjs/web';
import { Icon } from '@ultimat3/ui';
import { iconChevronRight } from '@ultimat3/ui/icons/chevron-right';
import { createMemo, Show } from 'solid-js';
import { isActive, needsYou } from '../parts/state';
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

/** Where another server has the arrow: with nothing to fold its name stands under the others all the same. */
export const NoArrow = (): JSX.Element => <span class={styles.none} />;

/** Whether one of its tasks waits for a person, and in how many something goes on. */
export function Folded(props: { readonly id: DeckId }): JSX.Element {
  const t = useT();
  const deck = useDeck();
  const all = createMemo(() =>
    deck
      .sessionIds(props.id)
      .flatMap((id) => [id, ...deck.beside(id)])
      .flatMap((id) => deck.session(id) ?? []),
  );
  const runs = (): number => all().filter(isActive).length;
  return (
    <>
      <Show when={all().some(needsYou)}>
        <span class={styles.dab} title={t('deck.needs.title')} />
      </Show>
      <Show when={runs() > 0}>
        <span class={styles.runs}>{t('deck.side.runs', { count: runs() })}</span>
      </Show>
    </>
  );
}
