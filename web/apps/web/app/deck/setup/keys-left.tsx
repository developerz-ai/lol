// The servers that may still let in a relay one has left: said over any page, as leaving takes a
// few seconds, and the relay is not there to be asked again.

import type { JSX } from '@solidjs/web';
import { For } from 'solid-js';
import { Sheet } from '../parts/sheet';
import { useT } from '../parts/text';
import { useDeck } from '../store/context';
import form from './form.module.scss';
import { bareKey } from './key-command';
import { KeyLine } from './key-line';

export function KeysLeft(): JSX.Element {
  const t = useT();
  const deck = useDeck();
  const names = (): string =>
    new Intl.ListFormat(t.locale).format(deck.keysLeft().map(({ name }) => name));
  return (
    <Sheet title={t('setup.relay.keptTitle')} onClose={deck.keysSeen}>
      <p class={form.words}>{t('setup.relay.kept', { names: names() })}</p>
      <For each={[...new Set(deck.keysLeft().flatMap(({ keys }) => keys))]}>
        {(key) => <KeyLine line={bareKey(key)} />}
      </For>
    </Sheet>
  );
}
