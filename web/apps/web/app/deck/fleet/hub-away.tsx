// The site does not answer, and this browser has nothing kept to show instead. That is no empty list:
// whoever has ten servers must not be told to set lol up.

import type { JSX } from '@solidjs/web';
import { createSignal } from 'solid-js';
import { Button } from '../parts/button';
import { Empty } from '../parts/empty';
import { PageHeader } from '../parts/header';
import { useT } from '../parts/text';
import { useDeck } from '../store/context';
import type { Deck } from '../store/types';
import styles from './fleet.module.scss';

/** With a relay that answers one can go on, whatever the site does. */
export const isCutOff = (deck: Deck): boolean =>
  deck.hubWhy() !== undefined && !deck.relays().some((relay) => relay.state() === 'online');

export function HubAway(): JSX.Element {
  const t = useT();
  const deck = useDeck();
  const [asks, setAsks] = createSignal(false);
  const again = async (): Promise<void> => {
    setAsks(true);
    for (const relay of deck.relays()) if (relay.state() === 'lost') relay.retry();
    // It rejects for nobody: why it is still away is on the page.
    await deck.askHub();
    setAsks(false);
  };
  const known = (): readonly string[] => deck.relays().map(({ name }) => name);
  return (
    <>
      <PageHeader noBack title={t('deck.fleet.title')} />
      <div class={styles.page}>
        <Empty
          title={deck.hubWhy()?.message ?? ''}
          action={
            <Button kind="primary" busy={asks()} onClick={() => void again()}>
              {t('deck.retry')}
            </Button>
          }
        >
          {known().length === 0
            ? t('deck.away.unknown')
            : t('deck.away.known', { relays: known().join(', ') })}
        </Empty>
      </div>
    </>
  );
}
