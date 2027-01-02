// One more server, over whatever page one is on.

import type { JSX } from '@solidjs/web';
import { createMemo, createSignal, Show } from 'solid-js';
import { useNav } from '../nav/nav';
import { Button } from '../parts/button';
import { Empty } from '../parts/empty';
import { SelectField } from '../parts/field';
import { Sheet } from '../parts/sheet';
import { useT } from '../parts/text';
import { useDeck } from '../store/context';
import type { DeckId, RelayLink } from '../store/types';
import form from './form.module.scss';
import { ServerForm } from './server-form';

export function AddBox(props: {
  readonly relay?: string | undefined;
  readonly onClose: () => void;
}): JSX.Element {
  const t = useT();
  const deck = useDeck();
  const nav = useNav();
  const [picked, setPicked] = createSignal<string | undefined>(() => props.relay);
  const online = createMemo((): readonly RelayLink[] =>
    deck.relays().filter((relay) => relay.state() === 'online'),
  );
  const relay = createMemo(
    (): RelayLink | undefined => online().find((each) => each.id === picked()) ?? online()[0],
  );
  // To the server when it is one, so that its steps are seen; else to the list.
  const go = (added: readonly DeckId[]): void => {
    const [only, more] = added;
    nav.go(only !== undefined && more === undefined ? { at: 'box', box: only } : { at: 'fleet' });
  };
  return (
    <Sheet title={t('setup.server.title')} onClose={props.onClose}>
      <Show
        when={relay()}
        fallback={
          <Empty
            title={t('setup.relay.none')}
            action={
              <Button kind="primary" onClick={() => nav.go({ at: 'setup' })}>
                {t('setup.relay.add')}
              </Button>
            }
          />
        }
      >
        {(one) => (
          <div class={form.form}>
            <Show when={online().length > 1}>
              <SelectField
                label={t('setup.server.relay')}
                value={one().id}
                options={online().map((each) => ({ value: each.id, label: each.name }))}
                onChange={setPicked}
              />
            </Show>
            <ServerForm autofocus relay={one()} onAdded={go} />
          </div>
        )}
      </Show>
    </Sheet>
  );
}
