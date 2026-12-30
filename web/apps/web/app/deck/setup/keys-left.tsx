// The servers that may still let in a relay one has left: said over any page, as leaving takes a
// few seconds, and the relay is not there to be asked again.

import type { JSX } from '@solidjs/web';
import type { KeptKeys } from '@web/protocol';
import { createMemo, For } from 'solid-js';
import { addressOf } from '../parts/address';
import { Sheet } from '../parts/sheet';
import { useT } from '../parts/text';
import { useDeck } from '../store/context';
import form from './form.module.scss';
import { bareKey } from './key-command';
import { KeyLine } from './key-line';

/** Two may have one name, so each is said with how one signs in there. */
const wordsOf = (server: KeptKeys): string =>
  server.name === server.host ? addressOf(server) : `${server.name} (${addressOf(server)})`;

/** Those with the same keys stand together: one key on five servers is one thing to look for. */
const together = (servers: readonly KeptKeys[]) => {
  const all = new Map<string, { readonly keys: readonly string[]; readonly names: string[] }>();
  for (const server of servers) {
    const keys = server.keys.toSorted();
    const same = keys.join('\n');
    const group = all.get(same) ?? { keys, names: [] };
    group.names.push(wordsOf(server));
    all.set(same, group);
  }
  return [...all.values()];
};

export function KeysLeft(): JSX.Element {
  const t = useT();
  const deck = useDeck();
  const names = new Intl.ListFormat(t.locale);
  const groups = createMemo(() => together(deck.keysLeft()));
  return (
    <Sheet title={t('setup.relay.keptTitle')} onClose={deck.keysSeen}>
      <p class={form.words}>{t('setup.relay.kept')}</p>
      <For each={groups()}>
        {(group) => (
          <section class={form.part}>
            <p class={form.lead}>{names.format(group.names)}</p>
            <For each={group.keys}>{(key) => <KeyLine line={bareKey(key)} />}</For>
          </section>
        )}
      </For>
    </Sheet>
  );
}
