// Pull requests as lines that lead to them. Of many the open ones stand there, and what is
// merged or closed is one line.
import type { JSX } from '@solidjs/web';
import { iconCheck } from '@ultimat3/ui/icons/check';
import type { Pr } from '@web/protocol';
import { createMemo, For, Show } from 'solid-js';
import { AwayLink } from '../nav/away-link';
import { useT } from '../parts/text';
import { webPage } from '../parts/web-page';
import { Folded } from './folded';
import { foldPrs, prState } from './pr';
import styles from './prs.module.scss';

interface PrsProps {
  readonly prs: readonly Pr[];
  /** In a narrow column of other lists. */
  readonly small?: boolean | undefined;
}

const Rows = (props: PrsProps): JSX.Element => {
  const t = useT();
  return (
    <ul class={[styles.prs, { [styles.small ?? '']: props.small === true }] as string[]}>
      <For each={props.prs} keyed={(pr) => `${pr.repo ?? ''}#${pr.number}`}>
        {(pr) => {
          const inside = (): JSX.Element => (
            <>
              <span class={styles.number}>
                {pr().repo ?? ''}#{pr().number}
              </span>
              <span class={styles.prTitle}>{pr().title ?? ''}</span>
              <span
                class={
                  [
                    styles.prState,
                    { [styles.merged ?? '']: pr().state.toLowerCase() === 'merged' },
                  ] as string[]
                }
              >
                {prState(t, pr().state)}
              </span>
            </>
          );
          return (
            <li>
              <Show
                when={webPage(pr().url ?? '')}
                fallback={<span class={styles.pr}>{inside()}</span>}
              >
                {(url) => (
                  <AwayLink class={styles.pr} href={url()}>
                    {inside()}
                  </AwayLink>
                )}
              </Show>
            </li>
          );
        }}
      </For>
    </ul>
  );
};

export function PrList(props: PrsProps): JSX.Element {
  const t = useT();
  const view = createMemo(() => foldPrs(props.prs));
  const words = (): string => {
    const { folded } = view();
    const merged = folded.filter(({ state }) => state.toLowerCase() === 'merged').length;
    return merged === folded.length
      ? t('session.pr.manyMerged', { count: merged })
      : t('session.pr.manyOver', { count: folded.length });
  };
  return (
    <div class={styles.all}>
      <Show when={view().shown.length > 0}>
        <Rows prs={view().shown} small={props.small} />
      </Show>
      <Show when={view().folded.length > 0}>
        <Folded glyph={iconCheck} words={words()}>
          <Rows prs={view().folded} small={props.small} />
        </Folded>
      </Show>
    </div>
  );
}
