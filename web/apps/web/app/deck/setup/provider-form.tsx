// A provider of models: a company one has a key for, a router with a sign-in, any other address.
// The relay checks it at once, so what is saved works.

import type { JSX } from '@solidjs/web';
import type { Problem, Provider, Sort } from '@web/protocol';
import { createMemo, createSignal, createUniqueId, For, Show } from 'solid-js';
import { Button, LinkButton } from '../parts/button';
import { Choice, type Option, TextField } from '../parts/field';
import { type DeckTranslator, useT } from '../parts/text';
import { Trouble } from '../parts/trouble';
import { useDeck } from '../store/context';
import { problemOf } from '../store/error';
import type { RelayLink } from '../store/types';
import styles from './form.module.scss';
import { cleanKey, type Kind, nameFor, PRESETS, presetOf, readUrl } from './presets';
import { RouterSignIn } from './router-sign-in';

export interface ProviderFormProps {
  readonly relay: RelayLink;
  /** Changes this one; unset: adds one. */
  readonly provider?: Provider | undefined;
  readonly onDone: (provider: Provider) => void;
  readonly onCancel?: (() => void) | undefined;
}

const isOpenRouter = (url: string | undefined): boolean =>
  url !== undefined && new URL(url).hostname === 'openrouter.ai';

const sortOptions = (t: DeckTranslator): readonly (Option<Sort> & { readonly means: string })[] => [
  {
    value: 'price',
    label: t('setup.provider.sortPrice'),
    means: t('setup.provider.sortPriceHint'),
  },
  {
    value: 'throughput',
    label: t('setup.provider.sortThroughput'),
    means: t('setup.provider.sortThroughputHint'),
  },
  {
    value: 'latency',
    label: t('setup.provider.sortLatency'),
    means: t('setup.provider.sortLatencyHint'),
  },
  {
    value: 'balanced',
    label: t('setup.provider.sortBalanced'),
    means: t('setup.provider.sortBalancedHint'),
  },
];

export function ProviderForm(props: ProviderFormProps): JSX.Element {
  const t = useT();
  const [kind, setKind] = createSignal<Kind>('openrouter');
  const group = createUniqueId();
  const kinds = (): readonly { readonly id: Kind; readonly label: string }[] => [
    ...PRESETS,
    { id: 'router', label: t('setup.provider.kindRouter') },
    { id: 'other', label: t('setup.provider.kindOther') },
  ];
  return (
    <div class={styles.form}>
      <Show when={props.provider === undefined}>
        <fieldset class={styles.kinds}>
          <legend class={styles.legend}>{t('setup.provider.kind')}</legend>
          <For each={kinds()} keyed={(each) => each.id}>
            {(each) => (
              <label class={styles.kind}>
                <input
                  type="radio"
                  class={styles.hidden}
                  name={group}
                  value={each().id}
                  checked={each().id === kind()}
                  onChange={() => setKind(each().id)}
                />
                {each().label}
              </label>
            )}
          </For>
        </fieldset>
      </Show>
      {/* Keyed: another company is another key, and a fresh form. */}
      <Show when={props.provider === undefined ? kind() : 'other'} keyed>
        {(chosen) =>
          chosen === 'router' ? (
            <RouterSignIn relay={props.relay} onDone={props.onDone} onCancel={props.onCancel} />
          ) : (
            <KeyForm
              relay={props.relay}
              provider={props.provider}
              kind={chosen}
              onDone={props.onDone}
              onCancel={props.onCancel}
            />
          )
        }
      </Show>
    </div>
  );
}

function KeyForm(props: ProviderFormProps & { readonly kind: Kind }): JSX.Element {
  const t = useT();
  const deck = useDeck();
  const preset = createMemo(() => presetOf(props.kind));
  const [address, setAddress] = createSignal(() => props.provider?.url ?? '');
  const [key, setKey] = createSignal('');
  const [sort, setSort] = createSignal<Sort>(() => props.provider?.sort ?? 'price');
  const [missing, setMissing] = createSignal(false);
  const [problem, setProblem] = createSignal<Problem | undefined>(() => props.provider?.why);
  const [busy, setBusy] = createSignal(false);

  const [wrong, setWrong] = createSignal(false);
  const url = (): string | undefined => preset()?.url ?? readUrl(address());
  const byHand = (): boolean => preset() === undefined;
  const sorts = createMemo(() => sortOptions(t));
  const means = (): string | undefined => sorts().find((each) => each.value === sort())?.means;
  const keyHint = (): string | undefined => {
    const end = props.provider?.key;
    if (end) return t('setup.provider.keyKeep', { end });
    return byHand() ? t('setup.provider.keyOptional') : undefined;
  };

  const save = async (): Promise<void> => {
    if (busy()) return; // Enter is not locked as the button is
    const typed = cleanKey(key());
    const at = url();
    const noKey = typed === '' && !byHand();
    setWrong(at === undefined);
    setMissing(noKey);
    if (at === undefined || noKey) return;
    setProblem(undefined);
    setBusy(true);
    const taken = props.relay.providers().map((provider) => provider.name);
    const wanted = preset()?.id;
    const name =
      props.provider?.name ??
      (wanted !== undefined && !taken.includes(wanted) ? wanted : nameFor(at, taken));
    try {
      const saved = await deck.call(props.relay.id, 'provider.set', {
        name,
        url: at,
        ...(typed === '' ? {} : { key: typed }),
        ...(isOpenRouter(at) ? { sort: sort() } : {}),
      });
      setKey('');
      props.onDone(saved);
    } catch (error) {
      setProblem(problemOf(error));
    } finally {
      setBusy(false);
    }
  };

  return (
    <>
      <Show when={byHand()}>
        <TextField
          label={t('setup.provider.address')}
          hint={t('setup.provider.addressHint')}
          machine
          value={address()}
          placeholder={t('setup.provider.addressExample')}
          error={wrong() ? t('setup.provider.addressWrong') : undefined}
          onInput={(value) => {
            setAddress(value);
            setWrong(false);
          }}
          onEnter={() => void save()}
        />
      </Show>
      <div class={styles.part}>
        <TextField
          label={t('setup.provider.key')}
          hint={keyHint()}
          type="secret"
          value={key()}
          error={missing() ? t('setup.provider.keyMissing') : undefined}
          onInput={(value) => {
            setKey(value);
            setMissing(false);
          }}
          onEnter={() => void save()}
        />
        <Show when={preset()}>
          {(one) => (
            <span class={styles.flush}>
              <LinkButton small away kind="quiet" href={one().keys}>
                {t('setup.provider.keyWhere', { host: new URL(one().keys).host })}
              </LinkButton>
            </span>
          )}
        </Show>
      </div>
      <Show when={isOpenRouter(url())}>
        <Choice
          label={t('setup.provider.sort')}
          hint={means()}
          value={sort()}
          options={sorts()}
          onChange={setSort}
        />
      </Show>
      <Show when={problem()}>{(what) => <Trouble problem={what()} />}</Show>
      <div class={styles.actions}>
        <Button kind="primary" busy={busy()} onClick={() => void save()}>
          {t('setup.provider.check')}
        </Button>
        <Show when={props.onCancel}>
          {(cancel) => (
            <Button kind="quiet" onClick={() => cancel()()}>
              {t('deck.cancel')}
            </Button>
          )}
        </Show>
      </div>
    </>
  );
}
