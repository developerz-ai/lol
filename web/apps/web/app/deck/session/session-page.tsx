// A task's page: its head, and below it the agent and its terminals. What can be done with a task
// is here, so that its head, its report and its keys do the same.
import type { JSX } from '@solidjs/web';
import { iconX } from '@ultimat3/ui/icons/x';
import type { Session, SessionState } from '@web/protocol';
import { createMemo, createSignal, onCleanup, onSettled, Show, untrack } from 'solid-js';
import { AboutButton } from '../aside/about-button';
import { Beside, useIsBeside } from '../aside/beside';
import { useNav } from '../nav/nav';
import type { SessionTab } from '../nav/place';
import { linkOf } from '../nav/place';
import { stays } from '../nav/stays';
import { IconButton, LinkButton } from '../parts/button';
import { Empty } from '../parts/empty';
import { PageHeader } from '../parts/header';
import { Menu, type MenuItem } from '../parts/menu';
import { SessionStateView, stateWord } from '../parts/session-state';
import { Confirm } from '../parts/sheet';
import { isRunning } from '../parts/state';
import { useT } from '../parts/text';
import { useToast } from '../parts/toast';
import { useDeck } from '../store/context';
import type { DeckId } from '../store/types';
import { Desk, type DeskHandle } from '../term/desk-view';
import { type Actions, ActionsContext } from './actions';
import { type AgentHandle, AgentView } from './agent-view';
import { createFeed } from './feed';
import { SessionContext } from './feed-context';
import { isOver } from './pr';
import { Rail } from './rail';
import styles from './session-page.module.scss';
import { modelName, money } from './words';

export interface SessionPageProps {
  readonly id: DeckId;
  readonly tab: SessionTab;
}

const Facts = (props: { readonly session: Session }): JSX.Element => {
  const t = useT();
  const deck = useDeck();
  const words = (): string => {
    const { session } = props;
    return [
      deck.box(session.box)?.name,
      money(t, session.costUsd, session.costEstimated),
      session.model === null ? undefined : modelName(session.model),
    ]
      .filter((each) => each !== undefined)
      .join(' · ');
  };
  return (
    <span class={styles.facts}>
      <SessionStateView inline session={props.session} />
      <span class={styles.words}>{words()}</span>
    </span>
  );
};

const NEEDS: ReadonlySet<SessionState> = new Set(['asking', 'blocked', 'done']);

/**
 * That it needs somebody, for who does not see it. What lol writes is a log and is read by who wants
 * to: read out as it comes, nothing else could be heard.
 */
const Said = (props: { readonly session: Session }): JSX.Element => {
  const t = useT();
  return (
    <p class={styles.said} role="status">
      {NEEDS.has(props.session.state)
        ? t('session.said', { name: props.session.name, state: stateWord(t, props.session) })
        : ''}
    </p>
  );
};

export function SessionPage(props: SessionPageProps): JSX.Element {
  const t = useT();
  const deck = useDeck();
  const nav = useNav();
  const toast = useToast();
  const { id } = props;
  const [asking, setAsking] = createSignal(false);
  const [busy, setBusy] = createSignal(false);
  let agent: AgentHandle | undefined;
  let desk: DeskHandle | undefined;
  const session = createMemo(() => deck.session(id));
  /** What is on the page goes a moment after the task does. */
  const last = createMemo((before: Session | undefined) => session() ?? before);
  const isBeside = useIsBeside();
  /** The terminal in front; the agent and its own terminal are where the task is. */
  const shell = createMemo(() => {
    const { tab } = props;
    return tab === 'agent' || tab === 'term' ? undefined : deck.session(tab);
  });
  onSettled(() => deck.look(id));
  /** The relay has not said yet what there is. */
  const early = (): boolean => {
    const state = deck.relayOf(id)?.state();
    return !deck.ready() || state === 'connecting';
  };

  /** One thing at a time, and its refusal in words. */
  const act = async (run: () => Promise<unknown>): Promise<void> => {
    if (busy()) return;
    setBusy(true);
    try {
      await run();
    } catch (error) {
      toast.fail(error);
    } finally {
      setBusy(false);
    }
  };
  /** The task of the address, at whatever tab. */
  const inPlace = (): DeckId | undefined => {
    const place = untrack(nav.place);
    return place.at === 'session' ? place.session : undefined;
  };
  const end = async (): Promise<void> => {
    // Read now: with the answer the task is gone from the list.
    const box = session()?.box;
    const before = inPlace();
    await deck.call(id, 'session.close', { session: id });
    // At its page there is nothing any more, whatever lies over it. Who went on stays there.
    if (inPlace() !== before) return;
    nav.go(box === undefined ? { at: 'fleet' } : { at: 'box', box }, { replace: true });
  };
  const actions: Actions = {
    again: () => {
      void act(async () => {
        const isHere = stays(nav);
        await deck.call(id, 'session.reset', { session: id });
        if (!isHere()) return;
        nav.go({ at: 'session', session: id }, { replace: true });
        agent?.compose();
      });
    },
    goOn: () => {
      const state = session()?.state;
      void act(async () => {
        if (state === 'queued' || state === 'ended') {
          await deck.call(id, 'session.resume', { session: id });
        } else {
          // Not a word of the page: lol's own way to say it, whatever language the page speaks.
          await agent?.say('go on');
        }
      });
    },
    stop: () => {
      void act(() => deck.call(id, 'session.esc', { session: id }));
    },
    terminal: () => desk?.enter('term'),
    close: () => {
      const one = session();
      if (one !== undefined && (isRunning(one) || one.state === 'queued')) {
        setAsking(true);
      } else void act(end);
    },
  };

  const items = (one: Session): readonly MenuItem[] => [
    ...(isRunning(one) || one.state === 'queued' || one.state === 'ended'
      ? []
      : [{ label: t('session.head.again'), onSelect: actions.again }]),
    {
      label: t('session.head.server', { box: deck.box(one.box)?.name ?? '' }),
      onSelect: () => nav.go({ at: 'box', box: one.box }),
    },
    { label: t('session.head.close'), onSelect: actions.close, danger: isRunning(one) },
  ];

  return (
    <Show
      when={session()}
      fallback={
        <div class={styles.page}>
          <PageHeader title={t('session.title')} />
          <Show when={!early()}>
            <div class={styles.gone}>
              <Empty
                title={t('session.gone.title')}
                action={
                  <LinkButton href={linkOf({ at: 'fleet' })}>{t('deck.nav.home')}</LinkButton>
                }
              >
                {t('session.gone.words')}
              </Empty>
            </div>
          </Show>
        </div>
      }
    >
      {(one) => {
        // For the transcript and for the sidebar beside it.
        const feed = createFeed(deck, id);
        onCleanup(feed.stop);
        return (
          <ActionsContext value={actions}>
            <SessionContext value={{ id, feed, session: () => last() ?? one() }}>
              <div class={styles.page}>
                <PageHeader
                  title={one().name}
                  sub={<Facts session={one()} />}
                  actions={
                    <>
                      <IconButton
                        icon={iconX}
                        label={t('session.close.action')}
                        disabled={busy()}
                        onClick={actions.close}
                      />
                      <Menu label={t('session.head.menu')} items={items(one())} />
                      <AboutButton />
                    </>
                  }
                />
                <Said session={one()} />
                <Beside
                  front={shell() ?? last()}
                  title={t('session.rail.label')}
                  // Another folder may be another repository.
                  known={
                    shell() === undefined ? one().prs.findLast((pr) => !isOver(pr)) : undefined
                  }
                  more={(pr) => <Rail above={pr()} />}
                >
                  <Desk
                    of={id}
                    task={id}
                    panes={['agent', 'term', ...deck.beside(id)]}
                    asked={props.tab}
                    // Going back leaves the task, not the tab.
                    onGo={(tab) => nav.go({ at: 'session', session: id, tab }, { replace: true })}
                    onEmpty={() => nav.back()}
                    agent={(handle) => {
                      desk = handle;
                      return (
                        <AgentView
                          id={id}
                          busy={busy()}
                          onAbout={isBeside() ? undefined : () => nav.open({ name: 'about' })}
                          ref={(it) => {
                            agent = it;
                          }}
                        />
                      );
                    }}
                  />
                </Beside>
              </div>
              <Show when={asking()}>
                <Confirm
                  title={t('session.close.title', { name: one().name })}
                  action={t('session.close.action')}
                  onConfirm={end}
                  onClose={() => setAsking(false)}
                >
                  {one().state === 'queued'
                    ? t('session.close.queued')
                    : t('session.close.running')}
                </Confirm>
              </Show>
            </SessionContext>
          </ActionsContext>
        );
      }}
    </Show>
  );
}
