// The folders and files of a server as a tree. A folder is read when it is opened.

import type { JSX } from '@solidjs/web';
import { Icon } from '@ultimat3/ui';
import { iconChevronDown } from '@ultimat3/ui/icons/chevron-down';
import { iconChevronRight } from '@ultimat3/ui/icons/chevron-right';
import { iconFolder } from '@ultimat3/ui/icons/folder';
import { iconFolderOpen } from '@ultimat3/ui/icons/folder-open';
import type { FileList } from '@web/protocol';
import { createSignal, For, onSettled, Show, untrack } from 'solid-js';
import { type DeckTranslator, useT } from '../parts/text';
import { Trouble } from '../parts/trouble';
import { useDeck } from '../store/context';
import { problemOf } from '../store/error';
import type { DeckId } from '../store/types';
import { FileIcon } from './file-icon';
import styles from './files.module.scss';
import type { Mark, Marks } from './marks';

export const inFolder = (dir: string, name: string): string => `${dir === '/' ? '' : dir}/${name}`;

/** Colours are not for everybody, so what they say is under the pointer too, and read out. */
const markWords = (t: DeckTranslator, mark: Mark | undefined): string | undefined => {
  if (mark === undefined) return undefined;
  if (mark.inside === undefined) return t(`deck.files.${mark.state}`);
  const words = mark.state === 'new' ? 'deck.files.newInside' : 'deck.files.changedInside';
  return t(words, { count: mark.inside });
};

export interface TreeProps {
  readonly box: DeckId;
  readonly dir: string;
  /** The file that is shown. */
  readonly open: string | undefined;
  readonly onOpen: (path: string) => void;
  /** What git says of the files and folders in it. */
  readonly marks: Marks;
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
          const isOpen = (): boolean => unfolded().has(entry.name);
          const mark = (): Mark | undefined => props.marks.get(path);
          return (
            <li>
              <button
                type="button"
                class={styles.row}
                style={{ '--level': `${level()}` }}
                data-state={mark()?.state}
                title={markWords(t, mark())}
                aria-expanded={entry.kind === 'dir' ? (isOpen() ? 'true' : 'false') : undefined}
                aria-current={props.open === path ? 'true' : undefined}
                onClick={() => (entry.kind === 'dir' ? toggle(entry.name) : props.onOpen(path))}
              >
                <span class={styles.fold}>
                  <Show when={entry.kind === 'dir'}>
                    <Icon glyph={isOpen() ? iconChevronDown : iconChevronRight} />
                  </Show>
                </span>
                <Show when={entry.kind === 'dir'} fallback={<FileIcon name={entry.name} />}>
                  <span class={[styles.sign, styles.grey] as string[]} aria-hidden="true">
                    <Icon glyph={isOpen() ? iconFolderOpen : iconFolder} />
                  </span>
                </Show>
                <span class={styles.name}>{entry.name}</span>
              </button>
              <Show when={entry.kind === 'dir' && isOpen()}>
                <Tree
                  box={props.box}
                  dir={path}
                  open={props.open}
                  onOpen={props.onOpen}
                  marks={props.marks}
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
