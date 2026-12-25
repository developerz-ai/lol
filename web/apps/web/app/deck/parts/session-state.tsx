// The state of a session as one short thing: how far it is while it works, else a word. With a dab
// of the highlighter when it needs a person, and only then.

import type { JSX } from '@solidjs/web';
import type { Session, SessionState } from '@web/protocol';
import { Match, Show, Switch } from 'solid-js';
import { useDeck } from '../store/context';
import { duration, percent } from './format';
import { Bar } from './meter';
import styles from './session-state.module.scss';
import { needsYou } from './state';
import { type DeckTranslator, useT } from './text';

const WORDS = {
  queued: 'deck.state.queued',
  starting: 'deck.state.starting',
  idle: 'deck.state.idle',
  working: 'deck.state.working',
  asking: 'deck.state.asking',
  paused: 'deck.state.paused',
  parked: 'deck.state.parked',
  done: 'deck.state.done',
  blocked: 'deck.state.blocked',
  stopped: 'deck.state.stopped',
  ended: 'deck.state.ended',
} as const satisfies Readonly<Record<SessionState, string>>;

export const stateWord = (t: DeckTranslator, session: Session): string =>
  t(
    session.kind === 'shell' && session.state === 'idle'
      ? 'deck.state.shell'
      : WORDS[session.state],
  );

/** `34m left`, or nothing while nobody can say. */
export const timeLeft = (t: DeckTranslator, session: Session): string | undefined =>
  session.eta === null
    ? undefined
    : t('deck.left', { time: duration(t.locale, session.eta.seconds) });

/** `3m ago`; under a minute nothing ticks. */
export const age = (t: DeckTranslator, now: number, then: number): string => {
  const seconds = (now - then) / 1000;
  return seconds < 60 ? t('deck.justNow') : t('deck.ago', { time: duration(t.locale, seconds) });
};

/** More of them do not fit the column of the figure. */
const MOST_STEPS = 99;

export interface SessionStateProps {
  readonly session: Session;
  /** For a narrow list: percent alone, and a mark in place of the marked word. */
  readonly short?: boolean | undefined;
  /** In a line of text, not in a column of others like it. */
  readonly inline?: boolean | undefined;
}

export function SessionStateView(props: SessionStateProps): JSX.Element {
  const t = useT();
  const deck = useDeck();
  /** Nobody can say how long it takes: how long it has taken is true. */
  const workedFor = (): string =>
    t('deck.workedFor', {
      time: duration(t.locale, (deck.now() - props.session.startedAt) / 1000),
    });
  /** Without a guess the percent is the list's own: said as such, or it is taken for time. */
  const far = (): string => {
    const { eta, percent: part, todo } = props.session;
    return props.short === true || eta !== null || todo.total === 0 || todo.total > MOST_STEPS
      ? percent(t.locale, part ?? 0)
      : t('deck.ofSteps', { done: todo.done, total: todo.total });
  };
  const measured = (): boolean =>
    props.session.state === 'working' && props.session.percent !== null;
  return (
    <Switch
      fallback={
        <span class={styles.word} title={props.session.reason}>
          {stateWord(t, props.session)}
        </span>
      }
    >
      <Match when={needsYou(props.session)}>
        <span class={styles.word} title={props.session.reason ?? stateWord(t, props.session)}>
          <span class={styles.dot} aria-hidden="true" />
          <span class={[styles.waits, { [styles.unseen ?? '']: props.short === true }] as string[]}>
            {stateWord(t, props.session)}
          </span>
        </span>
      </Match>
      <Match when={measured()}>
        <span
          class={[styles.progress, { [styles.inline ?? '']: props.inline === true }] as string[]}
        >
          <Show when={props.short !== true}>
            <Bar work value={props.session.percent} />
          </Show>
          <span class={styles.percent}>{far()}</span>
          <Show when={props.short !== true}>
            <span class={styles.left}>{timeLeft(t, props.session) ?? workedFor()}</span>
          </Show>
        </span>
      </Match>
      <Match when={props.session.state === 'working'}>
        <span class={styles.works}>
          {t('deck.state.working')}{' '}
          <Show when={props.short !== true}>
            <span class={styles.left}>{workedFor()}</span>
          </Show>
        </span>
      </Match>
    </Switch>
  );
}
