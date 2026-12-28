// The folders and files of a server as a tree. A folder is read when it is opened.

import type { JSX } from '@solidjs/web';
import { Icon } from '@ultimat3/ui';
import { iconChevronDown } from '@ultimat3/ui/icons/chevron-down';
import { iconChevronRight } from '@ultimat3/ui/icons/chevron-right';
import { iconFolder } from '@ultimat3/ui/icons/folder';
import { iconFolderOpen } from '@ultimat3/ui/icons/folder-open';
import type { FileList } from '@web/protocol';
import { createEffect, createMemo, createSignal, For, Show, untrack } from 'solid-js';
import { type DeckTranslator, useT } from '../parts/text';
import { Trouble } from '../parts/trouble';
import { useDeck } from '../store/context';
import { problemOf } from '../store/error';
import type { DeckId } from '../store/types';
import { FileIcon } from './file-icon';
import type { Goto } from './file-view';
import styles from './files.module.scss';
import { areOld, type Mark, type Marks, rowsOf } from './marks';
import { lists } from './places';

const NOTHING: Pick<FileList, 'entries' | 'more'> = { entries: [], more: false };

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
  /** The folders whose own files are shown, by path. */
  readonly unfolded: ReadonlySet<string>;
  readonly onFold: (path: string) => void;
  /** Its row is brought into sight. */
  readonly to: Pick<Goto, 'path'> | undefined;
  /** There are more rows than a moment ago, or others. */
  readonly onDrawn: () => void;
  /** What git says of the files and folders in it. */
  readonly marks: Marks;
  /** This folder is a repository of its own, whose changes nobody has asked for yet, maybe. */
  readonly onRepo: (dir: string) => void;
  /** The folder is not there any more: git alone knows what was in it. */
  readonly isGone?: boolean | undefined;
  readonly level?: number | undefined;
}

export function Tree(props: TreeProps): JSX.Element {
  const t = useT();
  const deck = useDeck();
  // As it was the last time, until the server has said how it is.
  const [found, setFound] = createSignal<FileList | undefined>(
    untrack(() => lists.of(props.box, props.dir)),
  );
  const [why, setWhy] = createSignal<ReturnType<typeof problemOf>>();
  const level = (): number => props.level ?? 0;
  const rows = createMemo(() => {
    const list = props.isGone === true || why() !== undefined ? NOTHING : found();
    return list === undefined ? [] : rowsOf(props.dir, list, props.marks);
  });
  const read = (): void => {
    const { box, dir } = untrack(() => ({ box: props.box, dir: props.dir }));
    deck.call(box, 'files.list', { box, dir }).then(
      (list) => {
        lists.keep(box, dir, list);
        setFound(list);
        setWhy(undefined);
        if (list.entries.some(({ name }) => name === '.git')) props.onRepo(dir);
      },
      (error) => setWhy(problemOf(error)),
    );
  };
  let isRead = false;
  /** What git had said when the folder was read once more for it: once is enough. */
  let checked: Marks | undefined;
  createEffect(
    () => ({ isGone: props.isGone === true, marks: props.marks, list: found() }),
    ({ isGone, marks, list }) => {
      if (isGone) {
        isRead = false; // should it come back
      } else if (!isRead) {
        isRead = true;
        read();
      } else if (list !== undefined && checked !== marks && areOld(list, marks)) {
        // Something of it is gone, says git: one of the two is older than the other.
        checked = marks;
        read();
      }
    },
  );
  createEffect(rows, () => props.onDrawn());
  return (
    <ul class={styles.rows}>
      <Show when={why()}>
        {(problem) => (
          <li>
            <Trouble inline problem={problem()} />
          </li>
        )}
      </Show>
      {/* A folder that is open stays so when git has said something new. */}
      <For each={rows()} keyed={({ kind, name }) => `${kind} ${name}`}>
        {(row) => {
          const { name, kind } = untrack(row);
          const path = inFolder(
            untrack(() => props.dir),
            name,
          );
          const isOpen = (): boolean => props.unfolded.has(path);
          let button: HTMLElement | undefined;
          createEffect(
            () => (props.to?.path === path ? props.to : undefined),
            (to) => {
              if (to !== undefined) button?.scrollIntoView({ block: 'nearest' });
            },
          );
          const mark = (): Mark | undefined => props.marks.get(path);
          return (
            <li>
              <button
                ref={(element) => {
                  button = element;
                }}
                type="button"
                class={styles.row}
                style={{ '--level': `${level()}` }}
                data-state={mark()?.state}
                data-gone={row().isGone ? 'true' : undefined}
                disabled={kind === 'file' && row().isGone}
                title={markWords(t, mark())}
                aria-expanded={kind === 'dir' ? (isOpen() ? 'true' : 'false') : undefined}
                aria-current={props.open === path ? 'true' : undefined}
                onClick={() => (kind === 'dir' ? props.onFold(path) : props.onOpen(path))}
              >
                <span class={styles.fold}>
                  <Show when={kind === 'dir'}>
                    <Icon glyph={isOpen() ? iconChevronDown : iconChevronRight} />
                  </Show>
                </span>
                <Show when={kind === 'dir'} fallback={<FileIcon name={name} />}>
                  <span class={[styles.sign, styles.grey] as string[]} aria-hidden="true">
                    <Icon glyph={isOpen() ? iconFolderOpen : iconFolder} />
                  </span>
                </Show>
                <span class={styles.name}>{name}</span>
              </button>
              <Show when={kind === 'dir' && isOpen()}>
                <Tree
                  box={props.box}
                  dir={path}
                  open={props.open}
                  onOpen={props.onOpen}
                  unfolded={props.unfolded}
                  onFold={props.onFold}
                  to={props.to}
                  onDrawn={props.onDrawn}
                  marks={props.marks}
                  onRepo={props.onRepo}
                  isGone={row().isGone}
                  level={level() + 1}
                />
              </Show>
            </li>
          );
        }}
      </For>
      <Show when={found()?.entries.length === 0 && rows().length === 0}>
        <li class={styles.none}>{t('deck.files.empty')}</li>
      </Show>
      <Show when={found()?.more}>
        <li class={styles.none}>{t('deck.files.more')}</li>
      </Show>
    </ul>
  );
}
