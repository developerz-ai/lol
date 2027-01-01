// Where the tree begins: its repository and the folders down to it, each one press away, and what is
// done with the tree as a whole. The buttons are there for a hand that is there.

import type { JSX } from '@solidjs/web';
import { iconCopyMinus } from '@ultimat3/ui/icons/copy-minus';
import { iconCornerLeftUp } from '@ultimat3/ui/icons/corner-left-up';
import { iconFilePlus } from '@ultimat3/ui/icons/file-plus';
import { iconFolderPlus } from '@ultimat3/ui/icons/folder-plus';
import { For, Show } from 'solid-js';
import { IconButton } from '../../parts/button';
import { useT } from '../../parts/text';
import { above } from '../paths';
import { crumbsOf } from './crumbs-of';
import styles from './tree.module.scss';

export function Crumbs(props: {
  readonly dir: string;
  readonly root: string | undefined;
  readonly onLead: (dir: string) => void;
  readonly onNew: (kind: 'dir' | 'file') => void;
  readonly onFoldAll: () => void;
}): JSX.Element {
  const t = useT();
  return (
    <div class={styles.top}>
      <span class={styles.crumbs} title={props.dir}>
        <For each={crumbsOf(props.dir, props.root)} keyed={({ dir }) => dir}>
          {(crumb) => (
            <Show
              when={crumb().dir !== props.dir}
              fallback={<span class={styles.here}>{crumb().name}</span>}
            >
              <button type="button" class={styles.crumb} onClick={() => props.onLead(crumb().dir)}>
                {crumb().name}
              </button>
              <span aria-hidden="true">/</span>
            </Show>
          )}
        </For>
      </span>
      <span class={styles.tools}>
        <IconButton
          small
          icon={iconFilePlus}
          label={t('tree.newFile')}
          onClick={() => props.onNew('file')}
        />
        <IconButton
          small
          icon={iconFolderPlus}
          label={t('tree.newFolder')}
          onClick={() => props.onNew('dir')}
        />
        <IconButton
          small
          icon={iconCopyMinus}
          label={t('tree.foldAll')}
          onClick={() => props.onFoldAll()}
        />
        <IconButton
          small
          icon={iconCornerLeftUp}
          label={t('tree.up')}
          disabled={props.dir === '/'}
          onClick={() => props.onLead(above(props.dir))}
        />
      </span>
    </div>
  );
}
