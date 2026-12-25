// From signed in to a running task on one page: a relay, a provider, servers. Each step is done
// where it stands, and shrinks to a line when it is.

import type { JSX } from '@solidjs/web';
import { Icon } from '@ultimat3/ui';
import { iconCheck } from '@ultimat3/ui/icons/check';
import type { Provider } from '@web/protocol';
import { createMemo, createSignal, For, onSettled, Show } from 'solid-js';
import { useNav } from '../nav/nav';
import { Button } from '../parts/button';
import { count } from '../parts/format';
import { PageHeader } from '../parts/header';
import { type DeckTranslator, useT } from '../parts/text';
import { useDeck } from '../store/context';
import type { DeckId, RelayLink } from '../store/types';
import { BoxProgress } from './box-progress';
import styles from './first-steps.module.scss';
import form from './form.module.scss';
import { hostOf } from './join';
import page from './page.module.scss';
import { ProviderForm } from './provider-form';
import { isReady } from './ready';
import { RelayForm } from './relay-form';
import { ServerForm } from './server-form';

/** `openrouter, 291 models`. */
export const providerLine = (t: DeckTranslator, provider: Provider): string =>
  provider.models === null
    ? provider.name
    : `${provider.name}, ${t('setup.provider.models', {
        count: provider.models,
      })}`;

const isComing = (relay: RelayLink): boolean =>
  relay.state() === 'connecting' || relay.state() === 'lost';

function Step(props: {
  readonly number: number;
  readonly title: string;
  readonly done: boolean;
  /** Its turn has not come: it says why, and shows nothing to do. */
  readonly later?: boolean | undefined;
  readonly children: JSX.Element;
}): JSX.Element {
  const t = useT();
  return (
    <section class={[styles.step, { [styles.later ?? '']: props.later === true }] as string[]}>
      <span class={styles.number} aria-hidden="true">
        <Show when={props.done} fallback={count(t.locale, props.number)}>
          <Icon glyph={iconCheck} />
        </Show>
      </span>
      <div class={styles.body}>
        <h2 class={styles.title}>{props.title}</h2>
        <Show when={props.later === true} fallback={props.children}>
          <p class={form.words}>{t('setup.step.later')}</p>
        </Show>
      </div>
    </section>
  );
}

export function FirstSteps(): JSX.Element {
  const t = useT();
  const deck = useDeck();
  const nav = useNav();
  const [moreProviders, setMoreProviders] = createSignal(false);
  const [moreServers, setMoreServers] = createSignal(false);

  // The first server would turn this page into the list of servers, under somebody's hands.
  onSettled(() => {
    if (nav.place().at !== 'setup') nav.go({ at: 'setup' }, { replace: true });
  });

  /**
   * The relay the steps are about: the first that answers. It stays the one through a gap in the
   * connection, or a form somebody is filling in would go away under their hands.
   */
  const relay = createMemo((before: RelayLink | undefined): RelayLink | undefined => {
    const all = deck.relays();
    return (
      all.find((each) => each.id === before?.id && each.state() !== 'refused') ??
      all.find((each) => each.state() === 'online')
    );
  });
  /**
   * What the first step shows: a relay, also one that has yet to answer, or `null` for the form.
   * The form stays until a relay answers: the one that is being joined is on the list meanwhile.
   */
  const named = createMemo((before: RelayLink | null | undefined): RelayLink | null | undefined => {
    if (!deck.ready()) return undefined;
    const waited = before === null ? undefined : deck.relays().find(isComing);
    return relay() ?? waited ?? null;
  });
  const providers = (): readonly Provider[] => relay()?.providers() ?? [];
  const boxes = createMemo((): readonly DeckId[] =>
    deck.boxIds().filter((id) => deck.relayOf(id)?.id === relay()?.id),
  );
  const readyBox = createMemo((): DeckId | undefined =>
    boxes().find((id) => {
      const box = deck.box(id);
      return box !== undefined && isReady(box);
    }),
  );

  return (
    <>
      <PageHeader noBack title={t('setup.title')} />
      <div class={page.page}>
        <p class={form.words}>{t('setup.intro')}</p>

        <Step number={1} title={t('setup.step.relay')} done={relay() !== undefined}>
          <Show when={named() === null}>
            <p class={form.words}>{t('setup.relay.is')}</p>
            <RelayForm address={deck.relays()[0]?.address} onJoined={() => undefined} />
          </Show>
          <Show when={named()}>
            {(one) => (
              <p class={styles.line}>
                {hostOf(one().address)}
                <Show when={one().state() !== 'online'}>
                  , {t(`setup.relay.state.${one().state()}`)}
                </Show>
              </p>
            )}
          </Show>
        </Step>

        <Step
          number={2}
          title={t('setup.step.provider')}
          done={providers().length > 0}
          later={relay() === undefined}
        >
          <Show when={relay()}>
            {(one) => (
              <>
                <For each={providers()} keyed={(provider) => provider.name}>
                  {(provider) => <p class={styles.line}>{providerLine(t, provider())}</p>}
                </For>
                <Show
                  when={providers().length === 0 || moreProviders()}
                  fallback={
                    <div>
                      <Button small onClick={() => setMoreProviders(true)}>
                        {t('setup.provider.another')}
                      </Button>
                    </div>
                  }
                >
                  <p class={form.words}>{t('setup.step.providerIs')}</p>
                  <ProviderForm relay={one()} onDone={() => setMoreProviders(false)} />
                </Show>
              </>
            )}
          </Show>
        </Step>

        <Step
          number={3}
          title={t('setup.step.servers')}
          done={readyBox() !== undefined}
          later={relay() === undefined}
        >
          <Show when={relay()}>
            {(one) => (
              <>
                <For each={boxes()}>{(id) => <BoxProgress id={id} />}</For>
                <Show
                  when={boxes().length === 0 || moreServers()}
                  fallback={
                    <div>
                      <Button small onClick={() => setMoreServers(true)}>
                        {t('setup.server.another')}
                      </Button>
                    </div>
                  }
                >
                  <p class={form.words}>{t('setup.step.serversIs')}</p>
                  <ServerForm relay={one()} onAdded={() => setMoreServers(false)} />
                </Show>
              </>
            )}
          </Show>
        </Step>

        <Show when={providers().length > 0 && readyBox()}>
          {(box) => (
            <section class={styles.done}>
              <h2 class={styles.title}>{t('setup.done.title')}</h2>
              <p class={form.words}>{t('setup.done.words')}</p>
              <div>
                <Button kind="primary" onClick={() => nav.open({ name: 'start', box: box() })}>
                  {t('setup.done.start')}
                </Button>
              </div>
            </section>
          )}
        </Show>
      </div>
    </>
  );
}
