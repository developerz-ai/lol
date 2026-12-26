// Which task or terminal it is, on two lines: the command, and under it the folder it runs in. Of
// many that run the same program the folder is what tells them apart, so it has a line of its own.

import type { JSX } from '@solidjs/web';
import { Icon } from '@ultimat3/ui';
import { iconTerminal } from '@ultimat3/ui/icons/terminal';
import type { Session } from '@web/protocol';
import { Show } from 'solid-js';
import { PathText } from './path-text';
import { SessionStateView } from './session-state';
import styles from './session-words.module.scss';
import { goalOf, isActive, needsYou } from './state';
import { type DeckTranslator, useT } from './text';

/** What was asked of lol, or the program in front; at its prompt a terminal is just that. */
export const commandOf = (t: DeckTranslator, session: Session): string =>
  session.kind === 'shell'
    ? (session.runs ?? t('deck.state.shell'))
    : (goalOf(session) ?? t('deck.noGoal'));

export function SessionWords(props: {
  readonly session: Session;
  /** Its server, where the list does not say it. */
  readonly on?: string | undefined;
}): JSX.Element {
  const t = useT();
  const isShell = (): boolean => props.session.kind === 'shell';
  /** What one looks for: something goes on there, or it waits for a person. */
  const isAlive = (): boolean => isActive(props.session) || needsYou(props.session);
  return (
    <span class={styles.words}>
      <span class={styles.line}>
        <Show when={isShell()}>
          <Icon glyph={iconTerminal} class={styles.icon} />
        </Show>
        <span class={[styles.command, { [styles.alive ?? '']: isAlive() }] as string[]}>
          {commandOf(t, props.session)}
        </span>
        <Show when={!isShell()}>
          {' '}
          <span class={styles.state}>
            <SessionStateView session={props.session} short />
          </span>
        </Show>
      </span>{' '}
      <span class={[styles.line, styles.folder] as string[]}>
        <PathText path={props.session.name} />{' '}
        <Show when={props.on}>{(name) => <span class={styles.on}>{name()}</span>}</Show>
      </span>
    </span>
  );
}
