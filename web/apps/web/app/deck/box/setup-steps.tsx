// The steps that make a server ready, while they run or when one did not go well.

import type { JSX } from '@solidjs/web';
import { Icon, type IconGlyph } from '@ultimat3/ui';
import { iconCheck } from '@ultimat3/ui/icons/check';
import { iconMinus } from '@ultimat3/ui/icons/minus';
import { iconX } from '@ultimat3/ui/icons/x';
import type { Step } from '@web/protocol';
import { createEffect, createSignal, For, Show, untrack } from 'solid-js';
import { Button, LinkButton } from '../parts/button';
import { CopyCode } from '../parts/code';
import { deviceCode, GITHUB_DEVICE } from '../parts/from-relay';
import { useT } from '../parts/text';
import { useToast } from '../parts/toast';
import { useDeck } from '../store/context';
import type { DeckId } from '../store/types';
import styles from './setup-steps.module.scss';
import { stepName } from './steps';

const SIGNS: Partial<Record<Step['state'], IconGlyph>> = {
  done: iconCheck,
  failed: iconX,
  skipped: iconMinus,
};

const ENDED_WITHOUT: ReadonlySet<Step['state']> = new Set(['skipped', 'failed']);

/** A code waits to be typed at GitHub: the relay says it as what the step is at. */
const waits = (step: Step): boolean =>
  step.id === 'github' && step.state === 'doing' && step.detail !== undefined;

export function SetupSteps(props: {
  readonly id: DeckId;
  readonly steps: readonly Step[];
}): JSX.Element {
  const t = useT();
  const doing = (step: Step): string => (step.state === 'doing' ? t('deck.step.doing') : '');
  return (
    <ol class={styles.steps}>
      <For each={props.steps} keyed={(step) => step.id}>
        {(step) => (
          <li class={[styles.step, styles[step().state]] as string[]}>
            <span class={styles.sign}>
              <Show when={SIGNS[step().state]}>{(glyph) => <Icon glyph={glyph()} />}</Show>
            </span>
            <span class={styles.name}>{stepName(t, step().id)}</span>
            <span class={styles.detail}>
              {waits(step()) ? '' : (step().detail ?? doing(step()))}
            </span>
            <Show
              when={waits(step()) || (step().id === 'github' && ENDED_WITHOUT.has(step().state))}
            >
              <div class={styles.more}>
                <GithubSignIn id={props.id} state={step().state} />
              </div>
            </Show>
          </li>
        )}
      </For>
    </ol>
  );
}

/** `gh` on the server, signed in by a code typed at GitHub. The step says when it is done. */
export function GithubSignIn(props: {
  readonly id: DeckId;
  readonly state: Step['state'];
}): JSX.Element {
  const t = useT();
  const deck = useDeck();
  const toast = useToast();
  const [busy, setBusy] = createSignal(false);
  const [code, setCode] = createSignal<string | undefined>(undefined);
  const begin = async (): Promise<void> => {
    setBusy(true);
    try {
      const given = deviceCode((await deck.call(props.id, 'box.github', { box: props.id })).code);
      if (given === undefined) toast.say(t('deck.github.notGithub'));
      setCode(given);
    } catch (error) {
      toast.fail(error);
    }
    setBusy(false);
  };
  createEffect(
    () => props.state,
    (state) => {
      // Not typed in time: that code is worth nothing any more.
      if (state === 'failed') setCode(undefined);
      // One waits from before this page was open: asked again the relay answers the same.
      else if (state === 'doing' && untrack(code) === undefined && !untrack(busy))
        void untrack(begin);
    },
  );
  return (
    <Show
      when={code()}
      fallback={
        <Button small busy={busy()} onClick={() => void begin()}>
          {t('deck.github.signIn')}
        </Button>
      }
    >
      {(given) => (
        <div class={styles.code}>
          <p class={styles.words}>{t('deck.github.type')}</p>
          <CopyCode large text={given()} />
          <LinkButton away kind="primary" href={GITHUB_DEVICE}>
            {t('deck.github.open')}
          </LinkButton>
        </div>
      )}
    </Show>
  );
}
