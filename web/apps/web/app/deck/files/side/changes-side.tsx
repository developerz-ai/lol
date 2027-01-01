// "Changes" beside the file that is read: what is not as in the last commit, repository by
// repository, each under its branch.

import type { JSX } from '@solidjs/web';
import type { ChangedFile } from '@web/protocol';
import { For, Show } from 'solid-js';
import { ChangesList } from '../../git/changes-list';
import { RepoHead } from '../../git/repo-head';
import { asShown } from '../../parts/from-relay';
import { useT } from '../../parts/text';
import type { DeckId } from '../../store/types';
import { shownName } from '../paths';
import type { Told } from '../repos-here';
import styles from './side.module.scss';

export function ChangesSide(props: {
  readonly box: DeckId;
  readonly repos: readonly Told[];
  readonly open: string | undefined;
  readonly onOpen: (file: ChangedFile) => void;
}): JSX.Element {
  const t = useT();
  return (
    <nav
      class={styles.scroll}
      aria-label={t('tree.way.changes')}
      data-keys
      tabindex={-1}
      onFocus={(event) => {
        if (event.target !== event.currentTarget) return;
        event.currentTarget.querySelector<HTMLElement>('[data-row]')?.focus();
      }}
    >
      <For each={props.repos} keyed={({ root }) => root}>
        {(one) => (
          <section class={styles.repo} aria-label={shownName(one().root)}>
            {/* Alone it is the one that the window is called by. */}
            <Show when={props.repos.length > 1}>
              <h3 class={styles.name} title={asShown(one().root)}>
                {shownName(one().root)}
              </h3>
            </Show>
            <RepoHead box={props.box} said={one().said} />
            <ChangesList
              box={props.box}
              said={one().said}
              open={props.open}
              onOpen={props.onOpen}
            />
          </section>
        )}
      </For>
    </nav>
  );
}
