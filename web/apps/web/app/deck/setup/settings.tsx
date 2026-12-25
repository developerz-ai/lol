// What stays as one sets it: relays and servers, providers, the key, this device, the account. On
// a desktop the sections stand beside each other, on a phone each is a page of its own.

import type { JSX } from '@solidjs/web';
import { createSignal, For, Match, Show, Switch } from 'solid-js';
import { useNav } from '../nav/nav';
import { linkOf, type SettingsSection } from '../nav/place';
import { SelectField } from '../parts/field';
import { PageHeader } from '../parts/header';
import { useT } from '../parts/text';
import { useDeck } from '../store/context';
import type { RelayLink } from '../store/types';
import form from './form.module.scss';
import styles from './settings.module.scss';
import { AccountSettings } from './settings-account';
import { DeviceSettings } from './settings-device';
import { KeySettings } from './settings-key';
import { ProviderSettings } from './settings-providers';
import { RelaySettings } from './settings-relays';

const SECTIONS: readonly SettingsSection[] = ['relays', 'providers', 'key', 'look', 'account'];

export function Settings(props: { readonly section?: SettingsSection | undefined }): JSX.Element {
  const t = useT();
  const nav = useNav();
  const section = (): SettingsSection => props.section ?? 'relays';
  const name = (each: SettingsSection): string => t(`setup.settings.${each}`);
  return (
    <>
      <PageHeader
        title={props.section === undefined ? t('setup.settings.title') : name(section())}
      />
      <div
        class={[styles.settings, { [styles.list ?? '']: props.section === undefined }] as string[]}
      >
        <nav class={styles.nav} aria-label={t('setup.settings.title')}>
          <For each={SECTIONS}>
            {(each) => (
              <a
                class={styles.link}
                href={linkOf({ at: 'settings', section: each })}
                aria-current={section() === each ? 'page' : undefined}
                onClick={(event) => {
                  if (event.metaKey || event.ctrlKey || event.shiftKey) return;
                  event.preventDefault();
                  // Beside each other the sections are one page: back leaves the settings.
                  nav.go(
                    { at: 'settings', section: each },
                    { replace: props.section !== undefined },
                  );
                }}
              >
                {name(each)}
              </a>
            )}
          </For>
        </nav>
        <div class={styles.content}>
          <Switch>
            <Match when={section() === 'relays'}>
              <RelaySettings />
            </Match>
            <Match when={section() === 'providers'}>
              <OnRelay>{(relay) => <ProviderSettings relay={relay} />}</OnRelay>
            </Match>
            <Match when={section() === 'key'}>
              <OnRelay>{(relay) => <KeySettings relay={relay} />}</OnRelay>
            </Match>
            <Match when={section() === 'look'}>
              <DeviceSettings />
            </Match>
            <Match when={section() === 'account'}>
              <AccountSettings />
            </Match>
          </Switch>
        </div>
      </div>
    </>
  );
}

/** Providers and keys are a relay's: with more than one, which. */
function OnRelay(props: { readonly children: (relay: RelayLink) => JSX.Element }): JSX.Element {
  const t = useT();
  const deck = useDeck();
  const [picked, setPicked] = createSignal<string | undefined>();
  const relay = (): RelayLink | undefined =>
    deck.relays().find((each) => each.id === picked()) ??
    deck.relays().find((each) => each.state() === 'online') ??
    deck.relays()[0];
  return (
    <Show when={relay()} keyed fallback={<p class={form.words}>{t('setup.relay.none')}</p>}>
      {(one) => (
        <div class={form.form}>
          <Show when={deck.relays().length > 1}>
            <SelectField
              label={t('setup.settings.which')}
              value={one.id}
              options={deck.relays().map((each) => ({ value: each.id, label: each.name }))}
              onChange={setPicked}
            />
          </Show>
          {props.children(one)}
        </div>
      )}
    </Show>
  );
}
