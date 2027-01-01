// The files that are open, over the one that is read. One that was only looked at makes room for the
// next: its name leans, until a second press or a letter typed in it keeps it.
// Not `parts/tabs.tsx`: those are views of one thing, these are things, with a sign and a state each.

import type { JSX } from '@solidjs/web';
import { Icon } from '@ultimat3/ui';
import { iconX } from '@ultimat3/ui/icons/x';
import { createEffect, createMemo, For, Show, untrack } from 'solid-js';
import { asShown } from '../parts/from-relay';
import { withKey } from '../parts/keys-of';
import { tabStep } from '../parts/tab-step';
import { useT } from '../parts/text';
import { FileIcon } from './file-icon';
import styles from './file-tabs.module.scss';
import { labelsOf } from './labels';
import type { Tab } from './moves';

export interface FileTabsProps {
  /** Of each tab, and of the file under them. */
  readonly id: string;
  readonly tabs: readonly Tab[];
  readonly open: string | undefined;
  readonly unsaved: readonly string[];
  readonly onShow: (path: string) => void;
  readonly onKeep: (path: string) => void;
  readonly onClose: (path: string) => void;
}

/** Of the tab at this place, for who names it. */
export const tabId = (id: string, at: number): string => `${id}-tab-${at}`;

export function FileTabs(props: FileTabsProps): JSX.Element {
  const t = useT();
  let list: HTMLElement | undefined;
  const at = (): number => props.tabs.findIndex(({ path }) => path === props.open);
  const labels = createMemo(() => labelsOf(props.tabs));
  /** The one that Tab leads to; without a file in front the first. */
  const stop = (): number => Math.max(0, at());
  createEffect(at, (index) => {
    const tab = list?.querySelectorAll<HTMLElement>('[role="tab"]')[index];
    const cell = tab?.parentNode as Element | undefined;
    cell?.scrollIntoView?.({ block: 'nearest', inline: 'nearest' });
  });
  const step = (event: KeyboardEvent): void => {
    const next = tabStep(event.key, stop(), props.tabs.length);
    const to = next === undefined ? undefined : props.tabs[next]?.path;
    if (next === undefined || to === undefined) return;
    event.preventDefault();
    props.onShow(to);
    list?.querySelectorAll<HTMLElement>('[role="tab"]')[next]?.focus();
  };
  return (
    <div
      ref={(element) => {
        list = element;
      }}
      class={styles.tabs}
      // A wheel has one direction, and so have they.
      onWheel={(event) => {
        if (list !== undefined && event.deltaX === 0) list.scrollLeft += event.deltaY;
      }}
    >
      {/* Its tabs, and not their crosses: a list of tabs holds nothing else for who hears it. */}
      <span
        class={styles.list}
        role="tablist"
        aria-label={t('tree.open')}
        aria-owns={props.tabs.map((_, index) => tabId(props.id, index)).join(' ')}
      />
      <For each={props.tabs} keyed={({ path }) => path}>
        {(tab, index) => {
          const { path } = untrack(tab);
          const label = () => labels().get(path);
          const isUnsaved = (): boolean => props.unsaved.includes(path);
          return (
            <span
              class={styles.cell}
              data-kept={tab().isKept ? 'true' : undefined}
              data-open={props.open === path ? 'true' : undefined}
              data-unsaved={isUnsaved() ? 'true' : undefined}
            >
              <button
                type="button"
                role="tab"
                id={tabId(props.id, index())}
                class={styles.tab}
                title={`${asShown(path)}${isUnsaved() ? `\n${t('deck.files.unsaved')}` : ''}`}
                aria-selected={props.open === path ? 'true' : 'false'}
                aria-controls={props.open === path ? `${props.id}-file` : undefined}
                tabindex={index() === stop() ? 0 : -1}
                onClick={() => props.onShow(path)}
                onDblClick={() => props.onKeep(path)}
                onAuxClick={(event) => {
                  if (event.button === 1) props.onClose(path);
                }}
                onKeyDown={(event) => {
                  if (event.key === 'Delete') props.onClose(path);
                  else step(event);
                }}
              >
                <FileIcon name={label()?.name ?? ''} />
                <span class={styles.name}>{label()?.name}</span>
                <Show when={label()?.folder}>
                  {(folder) => <span class={styles.folder}> {folder()}</span>}
                </Show>
              </button>
              {/* A keyboard walks the tabs alone, and has Delete on each. */}
              <button
                type="button"
                class={styles.close}
                title={withKey(
                  t('tree.close', { name: label()?.name ?? '' }),
                  props.open === path ? 'closeTab' : undefined,
                )}
                aria-label={t('tree.close', { name: label()?.name ?? '' })}
                tabindex={-1}
                onClick={() => props.onClose(path)}
              >
                <Icon glyph={iconX} />
              </button>
            </span>
          );
        }}
      </For>
    </div>
  );
}
