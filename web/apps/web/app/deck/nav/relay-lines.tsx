// What stands between the page and the truth: one line for each relay that does not answer. What
// it said last stays on the page below.

import type { JSX } from '@solidjs/web';
import { createMemo, createSignal, For, Match, Show, Switch } from 'solid-js';
import { Button, LinkButton } from '../parts/button';
import { duration } from '../parts/format';
import { Confirm } from '../parts/sheet';
import { useT } from '../parts/text';
import { useDeck } from '../store/context';
import type { RelayLink } from '../store/types';
import { linkOf } from './place';
import styles from './relay-lines.module.scss';

const FRESH_S = 60;
const CHANGED = 'relay_changed';

const isDown = (relay: RelayLink): boolean =>
  relay.state() === 'lost' || relay.state() === 'refused';

export function RelayLines(): JSX.Element {
  const deck = useDeck();
  const down = createMemo((): readonly RelayLink[] => {
    const all = deck.relays().filter(isDown);
    // A device that is offline has lost all of them for one reason: said once.
    const said = (relay: RelayLink): string | undefined => relay.why()?.message;
    return all.filter((relay, at) => all.findIndex((one) => said(one) === said(relay)) === at);
  });
  return <For each={down()}>{(relay) => <Line relay={relay} />}</For>;
}

function Line(props: { readonly relay: RelayLink }): JSX.Element {
  const t = useT();
  const deck = useDeck();
  const code = (): string | undefined => props.relay.why()?.code;
  const [sure, setSure] = createSignal(false);
  /** What happens now, and how old the page below is once that matters. */
  const then = (): string | undefined => {
    if (props.relay.state() !== 'lost') return props.relay.why()?.fix;
    const seen = props.relay.seenAt();
    const old = seen === null ? 0 : (deck.now() - seen) / 1000;
    return old < FRESH_S
      ? t('deck.relay.trying')
      : t('deck.relay.tryingOld', { time: duration(t.locale, old) });
  };
  const again = (): void => {
    // One that is another than before is told nothing until somebody says that it is theirs.
    for (const relay of deck.relays()) {
      if (isDown(relay) && relay.why()?.code !== CHANGED) relay.retry();
    }
  };
  return (
    <div class={styles.line} role="status">
      <p class={styles.words}>
        <span class={styles.why}>{props.relay.why()?.message}</span> {then()}
      </p>
      <Switch
        fallback={
          <Button small onClick={again}>
            {t('deck.retry')}
          </Button>
        }
      >
        <Match when={code() === CHANGED}>
          <span class={styles.ways}>
            <Button small onClick={() => setSure(true)}>
              {t('deck.relay.mine')}
            </Button>
            <LinkButton small href={linkOf({ at: 'settings', section: 'relays' })}>
              {t('deck.relay.settings')}
            </LinkButton>
          </span>
        </Match>
        <Match when={code() === 'old_page'}>
          <Button small onClick={() => location.reload()}>
            {t('deck.reload')}
          </Button>
        </Match>
        <Match
          when={code() === 'not_member' || code() === 'bad_password' || code() === 'old_relay'}
        >
          <LinkButton small href={linkOf({ at: 'settings', section: 'relays' })}>
            {t('deck.relay.settings')}
          </LinkButton>
        </Match>
      </Switch>
      <Show when={sure()}>
        <Confirm
          title={t('deck.relay.sureTitle', { name: props.relay.name })}
          action={t('deck.relay.sure')}
          onConfirm={async () => props.relay.accept()}
          onClose={() => setSure(false)}
        >
          {t('deck.relay.sureWords')}
        </Confirm>
      </Show>
    </div>
  );
}
