// The quieter facts of a server: its disk and what could go, who uses it, what it is.

import type { JSX } from '@solidjs/web';
import type { Box, Facts as BoxFacts, Cpu, Reclaim } from '@web/protocol';
import { createMemo, createSignal, For, onSettled, Show } from 'solid-js';
import { cpuName, cpuSize } from '../parts/cpu';
import { bytes, duration, percent, share } from '../parts/format';
import { levelOf } from '../parts/level';
import { Bar } from '../parts/meter';
import { type DeckTranslator, useT } from '../parts/text';
import { useDeck } from '../store/context';
import { quiet } from '../store/relay';
import type { DeckId } from '../store/types';
import { FreeSpace } from './alerts';
import styles from './details.module.scss';

const reclaimName = (t: DeckTranslator, id: string): string => {
  switch (id) {
    case 'docker-build':
      return t('deck.reclaim.dockerBuild');
    case 'docker-images':
      return t('deck.reclaim.dockerImages');
    case 'packages':
      return t('deck.reclaim.packages');
    case 'builds':
      return t('deck.reclaim.builds');
    case 'browsers':
      return t('deck.reclaim.browsers');
    case 'journal':
      return t('deck.reclaim.journal');
    case 'crashes':
      return t('deck.reclaim.crashes');
    default:
      return id;
  }
};

export function DiskCare(props: { readonly box: Box }): JSX.Element {
  const t = useT();
  const deck = useDeck();
  const disk = createMemo(() => deck.vitals(props.box.id)?.disk);
  const [asked, setAsked] = createSignal<readonly Reclaim[] | undefined>(undefined);
  const online = (): boolean => props.box.state === 'online';
  const found = (): readonly Reclaim[] => props.box.care.reclaim ?? asked() ?? [];
  onSettled(() => {
    if (!online()) return;
    void deck
      .call(props.box.id, 'box.reclaim', { box: props.box.id })
      .then((list) => void setAsked(() => list))
      // The disk is shown without it.
      .catch(quiet);
  });
  return (
    <Show when={disk()}>
      {(used) => (
        <section class={styles.part}>
          <h2 class={styles.title}>{t('deck.vital.disk')}</h2>
          <p class={styles.line}>
            <span>
              {t('deck.disk.free', { size: bytes(t.locale, used().total - used().used) })}
            </span>
            <span class={styles.dim}>
              {t('deck.vital.of', {
                used: bytes(t.locale, used().used),
                total: bytes(t.locale, used().total),
              })}
            </span>
          </p>
          <Bar value={share(used())} level={levelOf(share(used()))} />
          <Show when={online() && found().length > 0}>
            <dl class={styles.rows}>
              <For each={found()} keyed={(one) => one.id}>
                {(one) => (
                  <div class={styles.row}>
                    <dt>{reclaimName(t, one().id)}</dt>
                    <dd>{bytes(t.locale, one().bytes)}</dd>
                  </div>
                )}
              </For>
            </dl>
            <FreeSpace id={props.box.id} />
          </Show>
          <Show when={props.box.care.lastClean}>
            {(last) => (
              <p class={styles.note}>
                {t(last().auto ? 'deck.disk.cleanedItself' : 'deck.disk.cleaned', {
                  size: bytes(t.locale, last().freed),
                  time: duration(t.locale, (deck.now() - last().at) / 1000),
                })}
              </p>
            )}
          </Show>
        </section>
      )}
    </Show>
  );
}

export function Processes(props: { readonly id: DeckId }): JSX.Element {
  const t = useT();
  const deck = useDeck();
  const top = createMemo(() => deck.vitals(props.id)?.top ?? []);
  return (
    <Show when={top().length > 0}>
      <section class={styles.part}>
        <h2 class={styles.title}>{t('deck.processes.title')}</h2>
        <table class={styles.table}>
          <thead class={styles.heads}>
            <tr>
              <th scope="col">{t('deck.processes.name')}</th>
              <th scope="col">{t('deck.meter.cpu')}</th>
              <th scope="col">{t('deck.meter.memory')}</th>
            </tr>
          </thead>
          <tbody>
            <For each={top()} keyed={false}>
              {(process) => (
                <tr>
                  <td class={styles.process}>{process().name}</td>
                  <td>{percent(t.locale, process().cpu)}</td>
                  <td>{bytes(t.locale, process().mem)}</td>
                </tr>
              )}
            </For>
          </tbody>
        </table>
      </section>
    </Show>
  );
}

export function Facts(props: { readonly facts: BoxFacts; readonly limit: number }): JSX.Element {
  const t = useT();
  const deck = useDeck();
  const cpuWords = (cpu: Cpu): string => `${cpuName(cpu.model)} · ${cpuSize(t, cpu)}`;
  const rows = (): readonly { readonly name: string; readonly value: string }[] => [
    {
      name: t('deck.facts.uptime'),
      value: duration(t.locale, (deck.now() - props.facts.bootedAt) / 1000),
    },
    {
      name: t('deck.facts.machine'),
      value: t('deck.facts.cores', {
        count: props.facts.cores,
        ram: bytes(t.locale, props.facts.ram),
      }),
    },
    ...(props.facts.cpu === undefined
      ? []
      : [{ name: t('deck.cpu.title'), value: cpuWords(props.facts.cpu) }]),
    { name: t('deck.facts.system'), value: `${props.facts.os} ${props.facts.arch}` },
    { name: t('deck.step.lol'), value: props.facts.lol ?? t('deck.facts.none') },
    { name: t('deck.step.github'), value: props.facts.gh ?? t('deck.facts.signedOut') },
    { name: t('deck.edit.limit'), value: String(props.limit) },
  ];
  return (
    <section class={styles.part}>
      <h2 class={styles.title}>{t('deck.facts.title')}</h2>
      <dl class={styles.rows}>
        <For each={rows()} keyed={(row) => row.name}>
          {(row) => (
            <div class={styles.row}>
              <dt>{row().name}</dt>
              <dd>{row().value}</dd>
            </div>
          )}
        </For>
      </dl>
    </section>
  );
}
