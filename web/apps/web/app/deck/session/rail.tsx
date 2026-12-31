// What stays true while the transcript runs by: the goal, the list, the pull requests, the
// agents, the server and what it cost. In the right sidebar, below what changed.
import type { JSX } from '@solidjs/web';
import { Icon, type IconGlyph } from '@ultimat3/ui';
import { iconArrowRight } from '@ultimat3/ui/icons/arrow-right';
import { iconCheck } from '@ultimat3/ui/icons/check';
import { iconCircle } from '@ultimat3/ui/icons/circle';
import { iconEllipsis } from '@ultimat3/ui/icons/ellipsis';
import { iconX } from '@ultimat3/ui/icons/x';
import type { Pr, TodoItem } from '@web/protocol';
import { createMemo, For, onSettled, Show } from 'solid-js';
import { Part } from '../aside/part';
import { linkOf } from '../nav/place';
import { bytes, percent, share } from '../parts/format';
import { Meter } from '../parts/meter';
import { goalOf, isRunning } from '../parts/state';
import { useT } from '../parts/text';
import { useDeck } from '../store/context';
import { useNow, useSession } from './feed-context';
import { Folded } from './folded';
import { LaneRow } from './lanes';
import { PrList } from './prs';
import styles from './rail.module.scss';
import { countOf, viewOf } from './todo';
import { lasted, money, tokens } from './words';

const SIGNS: Readonly<Record<TodoItem['state'], IconGlyph>> = {
  done: iconCheck,
  in_progress: iconArrowRight,
  pending: iconCircle,
  dropped: iconX,
};

const Items = (props: { readonly items: readonly TodoItem[] }): JSX.Element => {
  const t = useT();
  return (
    <ol class={styles.todo}>
      <For each={props.items} keyed={(item) => item.text}>
        {(item) => (
          <li class={styles[item().state]}>
            <span class={styles.sign}>
              <Icon glyph={SIGNS[item().state]} />
            </span>
            <span>
              {item().text}
              <Show when={item().state === 'dropped'}> ({t('session.rail.dropped')})</Show>
            </span>
          </li>
        )}
      </For>
    </ol>
  );
};

const TodoList = (props: { readonly items: readonly TodoItem[] }): JSX.Element => {
  const t = useT();
  const { session } = useSession();
  const view = createMemo(() => viewOf(props.items, isRunning(session())));
  return (
    <div class={styles.list}>
      <Show when={view().folded.length > 0}>
        <Folded glyph={iconCheck} words={t('session.rail.over', { count: view().folded.length })}>
          <Items items={view().folded} />
        </Folded>
      </Show>
      <Items items={view().shown} />
      <Show when={view().later.length > 0}>
        <Folded
          glyph={iconEllipsis}
          words={t('session.rail.later', { count: view().later.length })}
        >
          <Items items={view().later} />
        </Folded>
      </Show>
    </div>
  );
};

const isSame = (one: Pr, other: Pr | undefined): boolean =>
  one.number === other?.number &&
  (one.url === undefined || other.url === undefined || one.url === other.url);

export function Rail(props: {
  /** The pull request that stands above, at its branch. */
  readonly above: Pr | undefined;
}): JSX.Element {
  const t = useT();
  const deck = useDeck();
  const { session } = useSession();
  const now = useNow();
  const box = createMemo(() => deck.box(session().box));
  const vitals = createMemo(() => deck.vitals(session().box));
  onSettled(() => deck.watch(session().box));
  const prs = createMemo(() =>
    (now().prs.length > 0 ? now().prs : session().prs).filter((pr) => !isSame(pr, props.above)),
  );
  const facts = createMemo(() =>
    [
      [t('setup.model.label'), session().model ?? undefined],
      [
        t('session.rail.time'),
        session().goal === null
          ? undefined
          : lasted(t, session().startedAt, isRunning(session()) ? deck.now() : session().changedAt),
      ],
      [t('session.rail.cost'), money(t, session().costUsd, session().costEstimated)],
      [t('session.rail.tokens'), session().tokens === 0 ? undefined : tokens(t, session().tokens)],
    ].filter((row): row is [string, string] => row[1] !== undefined),
  );
  return (
    <div class={styles.rail}>
      <Show when={goalOf(session())}>
        {(goal) => (
          <Part part="goal" name={t('session.compose.asGoal')}>
            <p class={styles.goal}>{goal()}</p>
          </Part>
        )}
      </Show>
      <Show when={now().todo.length > 0}>
        <Part
          part="todo"
          name={t('session.rail.todo')}
          note={t('deck.ofSteps', countOf(now().todo))}
        >
          <TodoList items={now().todo} />
        </Part>
      </Show>
      <Show when={prs().length > 0}>
        <Part part="prs" name={t('session.rail.prs')}>
          <PrList small prs={prs()} />
        </Part>
      </Show>
      <Show when={isRunning(session()) && now().agents.length > 0}>
        <Part part="agents" name={t('session.rail.agents')}>
          <ul class={styles.agents}>
            <For each={now().agents}>{(key) => <LaneRow key={key} />}</For>
          </ul>
        </Part>
      </Show>
      <Show when={box()}>
        {(it) => (
          <Part
            part="server"
            name={it().name}
            note={
              <a
                class={styles.server}
                href={linkOf({ at: 'box', box: it().id })}
                aria-label={t('session.head.server', { box: it().name })}
              >
                {t('session.rail.open')}
              </a>
            }
          >
            <Show when={vitals()}>
              {(now) => (
                <div class={styles.meters}>
                  <Meter
                    label={t('deck.meter.cpu')}
                    value={now().cpu}
                    text={percent(t.locale, now().cpu)}
                    level="calm"
                  />
                  <Meter
                    label={t('deck.meter.memory')}
                    value={share(now().mem)}
                    text={percent(t.locale, share(now().mem))}
                  />
                  <Meter
                    label={t('deck.meter.disk')}
                    value={share(now().disk)}
                    text={t('deck.disk.free', {
                      size: bytes(t.locale, now().disk.total - now().disk.used),
                    })}
                  />
                </div>
              )}
            </Show>
          </Part>
        )}
      </Show>
      <Show when={facts().length > 0}>
        <Part part="facts" name={t('session.rail.facts')}>
          <dl class={styles.facts}>
            <For each={facts()} keyed={([name]) => name}>
              {(row) => (
                <div>
                  <dt>{row()[0]}</dt>
                  <dd title={row()[1]}>{row()[1]}</dd>
                </div>
              )}
            </For>
          </dl>
        </Part>
      </Show>
    </div>
  );
}
