// The agent as a page: what it said and did, what it asks, and the line to it.
import type { JSX } from '@solidjs/web';
import type { Problem } from '@web/protocol';
import { createMemo, createSignal, Show } from 'solid-js';
import { Empty } from '../parts/empty';
import { goalOf, isRunning } from '../parts/state';
import { useT } from '../parts/text';
import { Trouble } from '../parts/trouble';
import { useDeck } from '../store/context';
import type { DeckId } from '../store/types';
import { useActions } from './actions';
import styles from './agent-view.module.scss';
import { AskCard } from './ask';
import { Composer, type ComposerHandle } from './composer';
import { useFeed, useNow, useSession } from './feed-context';
import { Live } from './live';
import { countOf, currentItem } from './todo';
import { type TranscriptHandle, TranscriptView } from './transcript-view';
import { Ended, Halted, Queued, Starting } from './waiting';

/** Where no sidebar says it: the item lol works at, and the way to the rest. */
const Strip = (props: { readonly onOpen: () => void }): JSX.Element => {
  const t = useT();
  const { session } = useSession();
  const now = useNow();
  const current = createMemo(() => (isRunning(session()) ? currentItem(now().todo) : undefined));
  const figures = createMemo(() => {
    const { done, total } = now().todo.length > 0 ? countOf(now().todo) : session().todo;
    const prs = now().prs.length > 0 ? now().prs : session().prs;
    return [
      total === 0 ? undefined : t('deck.ofSteps', { done, total }),
      prs.length === 0 ? undefined : t('deck.prs', { count: prs.length }),
    ]
      .filter((each) => each !== undefined)
      .join(' · ');
  });
  return (
    <button
      type="button"
      class={styles.strip}
      title={t('session.rail.more')}
      onClick={() => props.onOpen()}
    >
      <span class={styles.item}>
        {current()?.text ?? goalOf(session()) ?? t('session.rail.label')}
      </span>
      <span class={styles.figures}>{figures()}</span>
    </button>
  );
};

export interface AgentHandle {
  /** The cursor into the field, for a goal in this folder; what stands there stays. */
  compose(): void;
  /** Says a line as if it had been typed. */
  say(line: string): Promise<void>;
}

export interface AgentViewProps {
  readonly id: DeckId;
  /** What was asked of the task is on its way. */
  readonly busy: boolean;
  /** Opens what the sidebar says of the task, where that is not there. */
  readonly onAbout?: (() => void) | undefined;
  readonly ref: (handle: AgentHandle) => void;
}

export function AgentView(props: AgentViewProps): JSX.Element {
  const t = useT();
  const deck = useDeck();
  const actions = useActions();
  const { id } = props;
  const { feed, session } = useSession();
  const [over, setOver] = createSignal(false);
  let transcript: TranscriptHandle | undefined;
  let composer: ComposerHandle | undefined;

  const say = async (line: string): Promise<void> => {
    if (session().state === 'ended') await deck.call(id, 'session.resume', { session: id });
    const said = feed.say(line);
    transcript?.toEnd();
    await said;
  };
  props.ref({ compose: () => composer?.compose(), say });

  const failed = useFeed(feed, (each) => each.why());
  /** Why nothing moves here, and a line to lol is refused. */
  const away = createMemo((): Problem | undefined => {
    const box = deck.box(session().box);
    if (box?.state !== 'offline') return undefined;
    return box.why ?? { code: 'offline', message: t('deck.box.noAnswer') };
  });
  /** The last thing in the transcript is a report, and says itself why it stopped. */
  const reported = useFeed(feed, (each) => {
    const { order, block } = each.transcript();
    return !each.ready() || block(order().at(-1) ?? '')?.kind === 'end';
  });
  const halted = (): boolean =>
    !reported() && ['paused', 'blocked', 'stopped'].includes(session().state);
  const holdsFiles = (event: DragEvent): boolean =>
    event.dataTransfer?.types.includes('Files') === true;

  /** Escape stops what runs, a file dropped anywhere goes along: the whole view hears it. */
  const listen = (el: HTMLElement): void => {
    el.addEventListener('keydown', (event) => {
      const runs = ['working', 'asking', 'parked'].includes(session().state);
      if (event.key !== 'Escape' || event.isComposing || event.defaultPrevented || !runs) return;
      // A sheet over the page closes itself with the same key.
      if ((event.target as Element).closest('dialog') === null) actions.stop();
    });
    el.addEventListener('dragover', (event) => {
      if (!holdsFiles(event)) return;
      event.preventDefault();
      setOver(true);
    });
    el.addEventListener('dragleave', (event) => {
      if (!el.contains(event.relatedTarget as Node | null)) setOver(false);
    });
    el.addEventListener('drop', (event) => {
      if (!holdsFiles(event)) return;
      event.preventDefault();
      setOver(false);
      composer?.add([...(event.dataTransfer?.files ?? [])]);
    });
  };

  return (
    <div class={styles.agent} ref={listen}>
      <Show when={session().state !== 'queued'} fallback={<Queued busy={props.busy} />}>
        <div class={styles.column}>
          <Show when={props.onAbout}>{(open) => <Strip onOpen={open()} />}</Show>
          <TranscriptView
            ref={(handle) => {
              transcript = handle;
            }}
            empty={
              <Show when={session().state !== 'starting'}>
                <Empty title={t('session.log.empty.title')}>
                  {t('session.log.empty.words', { name: session().name })}
                </Empty>
              </Show>
            }
          >
            <Show when={failed() ?? away()}>{(why) => <Trouble problem={why()} />}</Show>
            <Show when={session().state === 'starting'}>
              <Starting />
            </Show>
            <Show when={session().state === 'working' || session().state === 'parked'}>
              <Live />
            </Show>
            <Show when={session().state === 'asking' ? session().ask : null}>
              {(ask) => (
                <AskCard
                  ask={ask()}
                  onAnswer={async (picks) => {
                    await deck.call(id, 'session.answer', { session: id, picks });
                  }}
                />
              )}
            </Show>
            <Show when={halted()}>
              <Halted busy={props.busy} />
            </Show>
            <Show when={session().state === 'ended'}>
              <Ended busy={props.busy} />
            </Show>
          </TranscriptView>
          <Composer
            ref={(handle) => {
              composer = handle;
            }}
            onSend={say}
          />
        </div>
      </Show>
      <Show when={over()}>
        <div class={styles.drop}>{t('session.compose.drop')}</div>
      </Show>
    </div>
  );
}
