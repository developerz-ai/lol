// A new server on its way to ready, in place: each step as it goes, and what to do about one that
// did not work.

import type { JSX } from '@solidjs/web';
import { Icon } from '@ultimat3/ui';
import { iconCheck } from '@ultimat3/ui/icons/check';
import type { Box } from '@web/protocol';
import { createSignal, Match, Show, Switch } from 'solid-js';
import { SetupSteps } from '../box/setup-steps';
import { isUnfinished } from '../box/steps';
import { Button } from '../parts/button';
import { bytes, count } from '../parts/format';
import { useT } from '../parts/text';
import { useToast } from '../parts/toast';
import { Trouble } from '../parts/trouble';
import { useDeck } from '../store/context';
import type { DeckId } from '../store/types';
import styles from './box-progress.module.scss';
import { LetIn } from './let-in';
import { addressOf } from './servers';

export function BoxProgress(props: { readonly id: DeckId }): JSX.Element {
  const deck = useDeck();
  return <Show when={deck.box(props.id)}>{(box) => <Progress box={box()} />}</Show>;
}

function Progress(props: { readonly box: Box }): JSX.Element {
  const t = useT();
  const deck = useDeck();
  const toast = useToast();
  /** Its owner says that what answers there is not their server. */
  const [disowned, setDisowned] = createSignal(false);
  const ask = (name: 'box.setup' | 'box.reconnect' | 'box.remove'): void =>
    void deck.call(props.box.id, name, { box: props.box.id }).catch(toast.fail);
  const failed = (): boolean => props.box.setup.some((step) => step.state === 'failed');
  const ready = (): string => {
    const facts = props.box.facts;
    if (facts === undefined) return t('setup.box.readyPlain');
    return t('setup.box.ready', {
      system: facts.os,
      cores: count(t.locale, facts.cores),
      ram: bytes(t.locale, facts.ram),
    });
  };
  const again = (name: 'box.setup' | 'box.reconnect'): JSX.Element => (
    <Button onClick={() => ask(name)}>{t('deck.retry')}</Button>
  );
  return (
    <section class={styles.box}>
      <h3 class={styles.head}>
        <span class={styles.name}>{props.box.name}</span>
        <span class={styles.address}>{addressOf(props.box)}</span>
      </h3>
      <Switch fallback={<SetupSteps id={props.box.id} steps={props.box.setup} />}>
        <Match when={props.box.state === 'refused' && !disowned()}>
          <LetIn box={props.box} onNo={() => setDisowned(true)} />
        </Match>
        <Match when={(props.box.state === 'offline' || disowned()) && props.box.why}>
          {(why) => (
            <>
              <Trouble
                problem={why()}
                action={
                  disowned() ? (
                    <Button onClick={() => setDisowned(false)}>
                      {t('setup.box.strangerAgain')}
                    </Button>
                  ) : (
                    again('box.reconnect')
                  )
                }
              />
              <div>
                <Button small kind="quiet" onClick={() => ask('box.remove')}>
                  {t('setup.box.remove')}
                </Button>
              </div>
            </>
          )}
        </Match>
        <Match when={props.box.state === 'online' && !isUnfinished(props.box.setup)}>
          <p class={styles.ready}>
            <Icon glyph={iconCheck} /> {ready()}
          </p>
        </Match>
      </Switch>
      <Show when={props.box.state === 'online' && failed()}>
        <div>{again('box.setup')}</div>
      </Show>
    </section>
  );
}
