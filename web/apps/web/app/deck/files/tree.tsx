// The folders and files of a server as a tree. A folder is read when it is opened.

import type { JSX } from '@solidjs/web';
import { Icon } from '@ultimat3/ui';
import { iconChevronDown } from '@ultimat3/ui/icons/chevron-down';
import { iconChevronRight } from '@ultimat3/ui/icons/chevron-right';
import type { FileList } from '@web/protocol';
import { createSignal, For, onSettled, Show, untrack } from 'solid-js';
import { useT } from '../parts/text';
import { Trouble } from '../parts/trouble';
import { useDeck } from '../store/context';
import { problemOf } from '../store/error';
import type { DeckId } from '../store/types';
import styles from './files.module.scss';

export const inFolder = (dir: string, name: string): string => `${dir === '/' ? '' : dir}/${name}`;

export interface TreeProps {
  readonly box: DeckId;
  readonly dir: string;
  /** The file that is shown. */
  readonly open: string | undefined;
  readonly onOpen: (path: string) => void;
  readonly level?: number | undefined;
}

export function Tree(props: TreeProps): JSX.Element {
  const t = useT();
  const deck = useDeck();
  const [found, setFound] = createSignal<FileList>();
  const [why, setWhy] = createSignal<ReturnType<typeof problemOf>>();
  const [unfolded, setUnfolded] = createSignal<ReadonlySet<string>>(new Set());
  const level = (): number => props.level ?? 0;
  onSettled(() => {
    const { box, dir } = untrack(() => ({ box: props.box, dir: props.dir }));
    deck.call(box, 'files.list', { box, dir }).then(setFound, (error) => setWhy(problemOf(error)));
  });
  const toggle = (name: string): void => {
    setUnfolded((was) => {
      const next = new Set(was);
      if (!next.delete(name)) next.add(name);
      return next;
    });
  };
  return (
    <ul class={styles.rows}>
      <Show when={why()}>
        {(problem) => (
          <li>
            <Trouble inline problem={problem()} />
          </li>
        )}
      </Show>
      {/* What git keeps for itself is nothing to read, and nothing to change by hand. */}
      <For each={found()?.entries.filter(({ name }) => name !== '.git') ?? []}>
        {(entry) => {
          const path = inFolder(props.dir, entry.name);
          return (
            <li>
              <button
                type="button"
                class={styles.row}
                style={{ '--level': `${level()}` }}
                aria-expanded={
                  entry.kind === 'dir' ? (unfolded().has(entry.name) ? 'true' : 'false') : undefined
                }
                aria-current={props.open === path ? 'true' : undefined}
                onClick={() => (entry.kind === 'dir' ? toggle(entry.name) : props.onOpen(path))}
              >
                <span class={styles.fold}>
                  <Show when={entry.kind === 'dir'}>
                    <Icon glyph={unfolded().has(entry.name) ? iconChevronDown : iconChevronRight} />
                  </Show>
                </span>
                <span class={styles.name}>{entry.name}</span>
              </button>
              <Show when={entry.kind === 'dir' && unfolded().has(entry.name)}>
                <Tree
                  box={props.box}
                  dir={path}
                  open={props.open}
                  onOpen={props.onOpen}
                  level={level() + 1}
                />
              </Show>
            </li>
          );
        }}
      </For>
      <Show when={found()?.entries.length === 0}>
        <li class={styles.none}>{t('deck.files.empty')}</li>
      </Show>
      <Show when={found()?.more}>
        <li class={styles.none}>{t('deck.files.more')}</li>
      </Show>
    </ul>
  );
}
