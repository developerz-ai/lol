// The agent as a page: what it said and did, what it asks, the line to it, and on a wide screen
// the rail beside it.
import type { JSX } from '@solidjs/web';
import { createMemo, createSignal, onCleanup, Show } from 'solid-js';
import { Empty } from '../parts/empty';
import { Sheet } from '../parts/sheet';
import { goalOf, isRunning } from '../parts/state';
import { useT } from '../parts/text';
import { Trouble } from '../parts/trouble';
import { useDeck } from '../store/context';
import type { DeckId } from '../store/types';
import { useActions } from './actions';
import styles from './agent-view.module.scss';
import { AskCard } from './ask';
import { Composer, type ComposerHandle } from './composer';
import { createFeed } from './feed';
import { SessionContext, useFeed, useNow, useSession } from './feed-context';
import { Live } from './live';
import { Rail } from './rail';
import { countOf, currentItem } from './todo';
import { type TranscriptHandle, TranscriptView } from './transcript-view';
import { Ended, Halted, Queued, Starting } from './waiting';

/**
 * The rail has room beside the transcript: what a window of `xl` leaves beside the sidebar. By the
 * room this view has, not by the window: a terminal may stand beside it.
 */
const WIDE_REM = 61;

/** Where the rail has no room: the item lol works at, and the way to the rest. */
const Strip = (props: { readonly onOpen: () => void }): JSX.Element => {
  const t = useT();
  const { session } = useSession();
  const now = useNow();
  const current = createMemo(() => (isRunning(session()) ? currentItem(now().todo) : undefined));
  const figures = createMemo(() => {
    const { done, total } = now().todo.length > 0 ? countOf(now().todo) : session().todo;
    const prs = now().prs.length > 0 ? now().prs : session().prs;
    return [
      total === 0 ? undefined : t('session.rail.progress', { done, total }),
      prs.length === 0 ? undefined : t('deck.prs', { count: prs.length }),
    ]
      .filter((each) => each !== undefined)
      .join(' · ');
  });
  return (
    <button
      type="button"
      class={styles.strip}
      title={t('session.rail.open')}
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
  /** The cursor into the field, for a goal in this folder. */
  compose(): void;
  /** Says a line as if it had been typed. */
  say(line: string): Promise<void>;
}

export interface AgentViewProps {
  readonly id: DeckId;
  /** What was asked of the task is on its way. */
  readonly busy: boolean;
  readonly ref: (handle: AgentHandle) => void;
}

export function AgentView(props: AgentViewProps): JSX.Element {
  const t = useT();
  const deck = useDeck();
  const actions = useActions();
  const { id } = props;
  const feed = createFeed(deck, id);
  onCleanup(feed.stop);
  const [wide, setWide] = createSignal(false);
  const sizes = new ResizeObserver(([entry]) => {
    const rem = Number.parseFloat(getComputedStyle(document.documentElement).fontSize) || 16;
    setWide((entry?.contentRect.width ?? 0) >= WIDE_REM * rem);
  });
  onCleanup(() => sizes.disconnect());
  const [about, setAbout] = createSignal(false);
  const [over, setOver] = createSignal(false);
  let transcript: TranscriptHandle | undefined;
  let composer: ComposerHandle | undefined;
  // The page shows this view only while there is a session; it goes before the view does.
  const session = createMemo(
    (before: ReturnType<typeof deck.session>) => deck.session(id) ?? before,
  );

  const say = async (line: string): Promise<void> => {
    if (session()?.state === 'ended') await deck.call(id, 'session.resume', { session: id });
    const said = feed.say(line);
    transcript?.toEnd();
    await said;
  };
  props.ref({ compose: () => composer?.write('', 'goal'), say });

  const failed = useFeed(feed, (each) => each.why());
  /** The last thing in the transcript is a report, and says itself why it stopped. */
  const reported = useFeed(feed, (each) => {
    const { order, block } = each.transcript();
    return !each.ready() || block(order().at(-1) ?? '')?.kind === 'end';
  });
  const halted = (): boolean =>
    !reported() && ['paused', 'blocked', 'stopped'].includes(session()?.state ?? '');
  const holdsFiles = (event: DragEvent): boolean =>
    event.dataTransfer?.types.includes('Files') === true;

  /** Escape stops what runs, a file dropped anywhere goes along: the whole view hears it. */
  const listen = (el: HTMLElement): void => {
    sizes.observe(el);
    el.addEventListener('keydown', (event) => {
      const runs = ['working', 'asking', 'parked'].includes(session()?.state ?? '');
      if (event.key !== 'Escape' || event.defaultPrevented || !runs) return;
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
    <Show when={session()}>
      {(one) => (
        <SessionContext value={{ id, feed, session: one }}>
          <div class={styles.agent} ref={listen}>
            <Show when={one().state !== 'queued'} fallback={<Queued busy={props.busy} />}>
              <div class={styles.column}>
                <Show when={!wide()}>
                  <Strip onOpen={() => setAbout(true)} />
                </Show>
                <TranscriptView
                  ref={(handle) => {
                    transcript = handle;
                  }}
                  empty={
                    <Show when={one().state !== 'starting'}>
                      <Empty title={t('session.log.empty.title')}>
                        {t('session.log.empty.words', { name: one().name })}
                      </Empty>
                    </Show>
                  }
                >
                  <Show when={failed()}>{(why) => <Trouble problem={why()} />}</Show>
                  <Show when={one().state === 'starting'}>
                    <Starting />
                  </Show>
                  <Show when={one().state === 'working' || one().state === 'parked'}>
                    <Live />
                  </Show>
                  <Show when={one().state === 'asking' ? one().ask : null}>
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
                  <Show when={one().state === 'ended'}>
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
              <Show when={wide()}>
                <aside class={styles.rail} aria-label={t('session.rail.label')}>
                  <Rail />
                </aside>
              </Show>
            </Show>
            <Show when={about()}>
              <Sheet title={t('session.rail.label')} onClose={() => setAbout(false)}>
                <Rail />
              </Sheet>
            </Show>
            <Show when={over()}>
              <div class={styles.drop}>{t('session.compose.drop')}</div>
            </Show>
          </div>
        </SessionContext>
      )}
    </Show>
  );
}
