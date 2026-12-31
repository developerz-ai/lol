// Where the repository of what is in view stands: its branch, what was not pushed or pulled yet, and
// the pull request of that branch with its checks.

import type { JSX } from '@solidjs/web';
import { Icon, type IconGlyph } from '@ultimat3/ui';
import { iconCheck } from '@ultimat3/ui/icons/check';
import { iconCircleCheck } from '@ultimat3/ui/icons/circle-check';
import { iconCircleDashed } from '@ultimat3/ui/icons/circle-dashed';
import { iconCircleX } from '@ultimat3/ui/icons/circle-x';
import { iconGitBranch } from '@ultimat3/ui/icons/git-branch';
import type { Pr, Repo } from '@web/protocol';
import { createEffect, createMemo, createSignal, onCleanup, Show } from 'solid-js';
import { AwayLink } from '../nav/away-link';
import { asSeen } from '../parts/from-relay';
import { PathText } from '../parts/path-text';
import { useT } from '../parts/text';
import { useToast } from '../parts/toast';
import { webPage } from '../parts/web-page';
import { equal } from '../session/equal';
import { prState } from '../session/pr';
import { useDeck } from '../store/context';
import type { DeckId } from '../store/types';
import { pullOf, pullsOf } from './pull';
import styles from './repo-head.module.scss';
import type { Said } from './repos';

/** How long it says that the branch was copied. */
const SAID_MS = 2000;

const SIGNS: Readonly<Record<NonNullable<Pr['checks']>, IconGlyph>> = {
  passed: iconCircleCheck,
  failed: iconCircleX,
  running: iconCircleDashed,
};

export interface RepoHeadProps {
  readonly box: DeckId;
  readonly said: Said | undefined;
  /** The one lol tells of, until the server was asked. */
  readonly known?: Pr | undefined;
}

export function RepoHead(props: RepoHeadProps): JSX.Element {
  const deck = useDeck();
  const repo = createMemo(() => props.said?.repo, { equals: equal });
  createEffect(
    () => ({ box: props.box, repo: repo() }),
    ({ box, repo: one }) => (one?.branch ? pullsOf(deck).hold(box, one) : undefined),
  );
  return (
    <Show when={repo()}>
      {(one) => (
        <div class={styles.repo}>
          <Branch repo={one()} />
          <Show when={pullOf(deck, props.box, one(), props.known)}>
            {(pr) => <PullLine pr={pr()} />}
          </Show>
        </div>
      )}
    </Show>
  );
}

function Branch(props: { readonly repo: Repo }): JSX.Element {
  const t = useT();
  const toast = useToast();
  const [copied, setCopied] = createSignal(false);
  let timer: ReturnType<typeof setTimeout> | undefined;
  onCleanup(() => clearTimeout(timer));
  const copy = async (name: string): Promise<void> => {
    try {
      await navigator.clipboard.writeText(asSeen(name));
    } catch (error) {
      toast.fail(error);
      return;
    }
    setCopied(true);
    clearTimeout(timer);
    timer = setTimeout(() => setCopied(false), SAID_MS);
  };
  /** `↑2 ↓1`, and in words where one points. */
  const steps = createMemo(() => {
    const { ahead, behind, upstream } = props.repo;
    if (upstream === null || ahead + behind === 0) return undefined;
    return {
      short: [ahead > 0 && `↑${ahead}`, behind > 0 && `↓${behind}`].filter(Boolean).join(' '),
      words: t('git.steps', { ahead, behind, upstream }),
    };
  });
  return (
    <div class={styles.line}>
      <Show
        when={props.repo.branch}
        fallback={
          <span class={styles.none}>
            {t('git.noBranch')} <span class={styles.commit}>{props.repo.commit}</span>
          </span>
        }
      >
        {(branch) => (
          <button
            type="button"
            class={styles.branch}
            title={`${branch()}\n${t(copied() ? 'deck.copied' : 'git.copy')}`}
            onClick={() => void copy(branch())}
          >
            <Icon glyph={copied() ? iconCheck : iconGitBranch} class={styles.icon} />
            <PathText path={branch()} />
          </button>
        )}
      </Show>
      <Show when={steps()}>
        {(it) => (
          <span class={styles.steps} role="img" title={it().words} aria-label={it().words}>
            {it().short}
          </span>
        )}
      </Show>
    </div>
  );
}

function PullLine(props: { readonly pr: Pr }): JSX.Element {
  const t = useT();
  const inside = (): JSX.Element => (
    <>
      <span class={styles.number}>#{props.pr.number}</span>{' '}
      <span class={styles.title}>{props.pr.title ?? ''}</span>{' '}
      <span class={[styles.state, styles[props.pr.state.toLowerCase()]] as string[]}>
        {prState(t, props.pr.state)}
      </span>
      <Show when={props.pr.checks}>
        {(checks) => (
          <span
            class={[styles.checks, styles[checks()]] as string[]}
            role="img"
            title={t(`git.checks.${checks()}`)}
            aria-label={t(`git.checks.${checks()}`)}
          >
            <Icon glyph={SIGNS[checks()]} />
          </span>
        )}
      </Show>
    </>
  );
  return (
    <Show when={webPage(props.pr.url ?? '')} fallback={<span class={styles.pull}>{inside()}</span>}>
      {(url) => (
        <AwayLink class={styles.pull} href={url()}>
          {inside()}
        </AwayLink>
      )}
    </Show>
  );
}
