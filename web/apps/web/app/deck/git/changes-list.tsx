// What is not as in the last commit, a line for each file: its name in git's colour, where it is, and
// how many lines came and went. In the right sidebar and in the files window.

import type { JSX } from '@solidjs/web';
import type { ChangedFile } from '@web/protocol';
import { createMemo, createSignal, For, Show } from 'solid-js';
import { FileIcon } from '../files/file-icon';
import { walk } from '../nav/walk';
import { Button } from '../parts/button';
import { PathText } from '../parts/path-text';
import { type DeckTranslator, useT } from '../parts/text';
import { Trouble } from '../parts/trouble';
import type { DeckId } from '../store/types';
import styles from './changes-list.module.scss';
import { inOrder } from './order';
import type { Said } from './repos';

/** So many are drawn before somebody asks for all of them. */
const MOST = 200;

export interface ChangesListProps {
  readonly box: DeckId;
  readonly said: Said;
  /** The path of the one that is open beside the list. */
  readonly open?: string | undefined;
  readonly onOpen: (file: ChangedFile) => void;
}

const split = (name: string): readonly [folder: string, file: string] => {
  const end = name.lastIndexOf('/');
  return [name.slice(0, Math.max(0, end)), name.slice(end + 1)];
};

const wordOf = (t: DeckTranslator, file: ChangedFile): string => {
  if (file.isConflict === true) return t('git.conflict');
  if (file.was !== undefined) return t('git.renamed', { was: file.was });
  return t(`git.${file.state}`);
};

/** `+12 −3`; nothing where nobody counted, or nothing came or went. */
export function Lines(props: {
  readonly added: number | undefined;
  readonly removed: number | undefined;
}): JSX.Element {
  return (
    <Show when={(props.added ?? 0) + (props.removed ?? 0) > 0}>
      <span class={styles.lines}>
        <Show when={props.added}>{(added) => <span class={styles.added}>+{added()}</span>}</Show>{' '}
        <Show when={props.removed}>{(removed) => <span>−{removed()}</span>}</Show>
      </span>
    </Show>
  );
}

export function ChangesList(props: ChangesListProps): JSX.Element {
  const t = useT();
  const [isWhole, setIsWhole] = createSignal(false);
  const files = createMemo(() => inOrder(props.said.files));
  const shown = createMemo(() => (isWhole() ? files() : files().slice(0, MOST)));
  return (
    <>
      <Show when={props.said.why}>{(why) => <Trouble inline problem={why()} />}</Show>
      <Show when={files().length === 0 && props.said.why === undefined}>
        <p class={styles.none}>{t('git.none')}</p>
      </Show>
      <ul class={styles.list} aria-label={t('git.label')}>
        <For each={shown()} keyed={(file) => file.path}>
          {(file) => {
            const parts = createMemo(() => split(file().name));
            return (
              <li>
                <button
                  type="button"
                  class={[styles.row, styles[file().state]] as string[]}
                  data-row
                  data-conflict={file().isConflict}
                  title={`${file().name}\n${wordOf(t, file())}`}
                  aria-current={props.open === file().path ? 'true' : undefined}
                  onKeyDown={(event) => walk(event, 'ul')}
                  onClick={() => props.onOpen(file())}
                >
                  <FileIcon name={parts()[1]} />
                  <span class={styles.where}>
                    <span class={styles.name}>
                      <PathText path={parts()[1]} />
                    </span>{' '}
                    <span class={styles.folder}>{parts()[0]}</span>
                  </span>{' '}
                  <span class={file().isConflict ? styles.conflict : styles.word}>
                    {wordOf(t, file())}
                  </span>{' '}
                  <Show when={!file().isConflict}>
                    <Lines added={file().added} removed={file().removed} />
                  </Show>
                </button>
              </li>
            );
          }}
        </For>
      </ul>
      <Show when={shown().length < files().length}>
        <Button small kind="quiet" onClick={() => setIsWhole(true)}>
          {t('git.all', { count: files().length })}
        </Button>
      </Show>
      <Show when={props.said.more}>
        <p class={styles.none}>{t('git.more')}</p>
      </Show>
    </>
  );
}
