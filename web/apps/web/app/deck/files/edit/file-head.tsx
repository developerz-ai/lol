// The line over a file, whatever is shown of it: where it is, how much of it has changed, and what can
// be done with it. On a phone, where it has no tab, its sign and the way back to the tree, too.

import type { JSX } from '@solidjs/web';
import { iconChevronLeft } from '@ultimat3/ui/icons/chevron-left';
import { Show } from 'solid-js';
import { IconButton } from '../../parts/button';
import { asShown } from '../../parts/from-relay';
import { PathText } from '../../parts/path-text';
import { useT } from '../../parts/text';
import { FileIcon } from '../file-icon';
import styles from './file.module.scss';

/** Lines since the last commit. */
export interface Count {
  readonly added: number;
  readonly removed: number;
}

/** They stay beside a `/` also where a line is cut. */
const SLASH = '\u00a0/\u00a0';

/** The folders on the way to a file, from its repository or else from the top. */
export const wayTo = (path: string, root: string | undefined): string => {
  const isInside = root !== undefined && path.startsWith(`${root}/`);
  const folders = path.slice(isInside ? root.length + 1 : 1).split('/');
  return folders.slice(0, -1).join(SLASH);
};

export function FileHead(props: {
  readonly path: string;
  /** Of the repository it is in. */
  readonly root?: string | undefined;
  readonly count?: Count | undefined;
  /** Whether it is saved, in a word. */
  readonly state: string;
  readonly onBack: () => void;
  readonly children: JSX.Element;
}): JSX.Element {
  const t = useT();
  const name = (): string => props.path.slice(props.path.lastIndexOf('/') + 1);
  const way = (): string => wayTo(props.path, props.root);
  return (
    <header class={styles.head}>
      <span class={styles.back}>
        <IconButton
          small
          icon={iconChevronLeft}
          label={t('deck.files.title')}
          onClick={() => props.onBack()}
        />
        <FileIcon name={name()} />
      </span>
      <span class={styles.path} title={asShown(props.path)}>
        <Show when={way()}>
          {(folders) => (
            <span class={styles.way}>
              <PathText path={folders()} />
              {SLASH}
            </span>
          )}
        </Show>
        <span class={styles.name}>{asShown(name())}</span>
      </span>
      <Show when={props.count}>
        {(count) => (
          <span class={styles.count} title={t('edit.count', { ...count() })}>
            <Show when={count().added > 0}>
              <span class={styles.added}>+{count().added}</span>
            </Show>
            <Show when={count().removed > 0}>
              <span class={styles.removed}>−{count().removed}</span>
            </Show>
          </span>
        )}
      </Show>
      <span class={styles.space} />
      <span class={styles.state} role="status">
        {props.state}
      </span>
      {props.children}
    </header>
  );
}
