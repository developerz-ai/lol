// The providers of a relay's member, and the model a new task starts with.

import type { JSX } from '@solidjs/web';
import type { Provider } from '@web/protocol';
import { createEffect, createSignal, For, Show } from 'solid-js';
import { Button } from '../parts/button';
import { SelectField } from '../parts/field';
import { Menu } from '../parts/menu';
import { Confirm } from '../parts/sheet';
import { useT } from '../parts/text';
import { useToast } from '../parts/toast';
import { Trouble } from '../parts/trouble';
import { useDeck } from '../store/context';
import { quiet } from '../store/relay';
import type { RelayLink } from '../store/types';
import form from './form.module.scss';
import { hostOf } from './join';
import { ProviderForm } from './provider-form';
import styles from './settings.module.scss';

export function ProviderSettings(props: { readonly relay: RelayLink }): JSX.Element {
  const t = useT();
  const toast = useToast();
  const [adding, setAdding] = createSignal(false);
  const none = (): boolean => props.relay.providers().length === 0;
  const added = (provider: Provider): void => {
    setAdding(false);
    toast.say(
      provider.models === null
        ? t('setup.provider.addedPlain', { name: provider.name })
        : t('setup.provider.added', { name: provider.name, count: provider.models }),
    );
  };
  return (
    <>
      <section class={styles.group}>
        <Show when={none()}>
          <p class={form.words}>{t('setup.provider.none')}</p>
        </Show>
        <ul class={styles.rows}>
          <For each={props.relay.providers()} keyed={(provider) => provider.name}>
            {(provider) => <Row relay={props.relay} provider={provider()} onSaved={added} />}
          </For>
        </ul>
        <Show
          when={adding() || none()}
          fallback={
            <div>
              <Button small onClick={() => setAdding(true)}>
                {t('setup.provider.add')}
              </Button>
            </div>
          }
        >
          <ProviderForm
            relay={props.relay}
            onDone={added}
            onCancel={none() ? undefined : () => setAdding(false)}
          />
        </Show>
      </section>
      <Show when={!none()}>
        <section class={styles.group}>
          <DefaultModel relay={props.relay} />
        </section>
      </Show>
    </>
  );
}

function Row(props: {
  readonly relay: RelayLink;
  readonly provider: Provider;
  readonly onSaved: (provider: Provider) => void;
}): JSX.Element {
  const t = useT();
  const deck = useDeck();
  const [over, setOver] = createSignal<'change' | 'remove' | undefined>();
  const facts = (): string => {
    const { url, key, models } = props.provider;
    return [
      hostOf(url),
      key === null ? t('setup.provider.noKey') : t('setup.provider.keyEnds', { end: key }),
      models === null ? t('setup.provider.local') : t('setup.provider.models', { count: models }),
    ].join(', ');
  };
  const remove = () => deck.call(props.relay.id, 'provider.remove', { name: props.provider.name });
  return (
    <li>
      <div class={styles.row}>
        <span class={styles.words}>
          <span class={styles.name}>{props.provider.name}</span>
          <span class={styles.sub}>{facts()}</span>
        </span>
        <Menu
          label={t('setup.server.menu', { name: props.provider.name })}
          items={[
            { label: t('setup.provider.change'), onSelect: () => setOver('change') },
            { label: t('setup.provider.remove'), danger: true, onSelect: () => setOver('remove') },
          ]}
        />
      </div>
      <Show when={over() !== 'change' && props.provider.why}>
        {(why) => <Trouble inline problem={why()} />}
      </Show>
      <Show when={over() === 'change'}>
        <div class={styles.edit}>
          <ProviderForm
            relay={props.relay}
            provider={props.provider}
            onDone={(provider) => {
              setOver(undefined);
              props.onSaved(provider);
            }}
            onCancel={() => setOver(undefined)}
          />
        </div>
      </Show>
      <Show when={over() === 'remove'}>
        <Confirm
          title={t('setup.provider.removeTitle', { name: props.provider.name })}
          action={t('setup.provider.remove')}
          onConfirm={remove}
          onClose={() => setOver(undefined)}
        >
          {t('setup.provider.removeWords')}
        </Confirm>
      </Show>
    </li>
  );
}

interface Model {
  readonly ref: string;
  readonly name: string;
}

function DefaultModel(props: { readonly relay: RelayLink }): JSX.Element {
  const t = useT();
  const deck = useDeck();
  const toast = useToast();
  const [models, setModels] = createSignal<readonly Model[]>([]);
  // Another provider, other models.
  createEffect(
    () =>
      props.relay
        .providers()
        .map((provider) => provider.name)
        .join(' '),
    () => {
      deck.call(props.relay.id, 'provider.models', {}).then(setModels, quiet);
    },
  );
  const now = (): string => props.relay.defaults()?.model ?? '';
  const options = (): readonly { readonly value: string; readonly label: string }[] => {
    const known = models().map((model) => ({ value: model.ref, label: model.ref }));
    const kept = now() !== '' && !known.some((each) => each.value === now());
    return [
      { value: '', label: t('setup.model.own') },
      ...(kept ? [{ value: now(), label: now() }] : []),
      ...known,
    ];
  };
  const choose = (ref: string): void =>
    void deck
      .call(props.relay.id, 'defaults.set', { model: ref === '' ? null : ref })
      .catch(toast.fail);
  return (
    <SelectField
      label={t('setup.model.label')}
      hint={t('setup.model.hint')}
      value={now()}
      options={options()}
      onChange={choose}
    />
  );
}
