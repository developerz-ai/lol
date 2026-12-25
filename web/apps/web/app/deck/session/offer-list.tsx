// The list over the field: what fits the command that is typed, one of them marked for the keys.
import type { JSX } from '@solidjs/web';
import { createEffect, For, Show } from 'solid-js';
import { useT } from '../parts/text';
import styles from './offer-list.module.scss';
import type { Offer } from './offers';

export interface OfferListProps {
  readonly id: string;
  readonly offers: readonly Offer[];
  readonly marked: Offer | undefined;
  readonly onTake: (offer: Offer) => void;
}

/** The marked one's element, for the field that keeps the focus. */
export const offerId = (list: string, offer: Offer): string =>
  `${list}-${offer.line.replaceAll(/\W+/g, '-')}`;

export function OfferList(props: OfferListProps): JSX.Element {
  const t = useT();
  const hint = (offer: Offer): string | undefined => {
    switch (offer.is) {
      case 'command':
        return t(`session.command.${offer.name}`);
      case 'level':
        return offer.name === 'auto' ? t('session.command.auto') : undefined;
      case 'model':
        return offer.ref;
    }
  };
  return (
    <div class={styles.list} id={props.id} role="listbox" aria-label={t('session.compose.offers')}>
      <For each={props.offers}>
        {(offer) => {
          let row: HTMLButtonElement | undefined;
          createEffect(
            () => props.marked === offer,
            (marked) => {
              if (marked) row?.scrollIntoView({ block: 'nearest' });
            },
          );
          return (
            <button
              ref={(el) => {
                row = el;
              }}
              type="button"
              role="option"
              id={offerId(props.id, offer)}
              aria-selected={props.marked === offer ? 'true' : 'false'}
              tabindex="-1"
              class={[styles.offer, { [styles.marked ?? '']: props.marked === offer }] as string[]}
              onClick={() => props.onTake(offer)}
            >
              <span
                class={[styles.name, { [styles.typed ?? '']: offer.is !== 'model' }] as string[]}
              >
                {offer.is === 'command' ? `/${offer.name}` : offer.name}
              </span>
              <Show when={hint(offer)}>
                {(words) => <span class={styles.does}>{words()}</span>}
              </Show>
            </button>
          );
        }}
      </For>
    </div>
  );
}
