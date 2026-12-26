// The end of work: what came of it first, then what was checked, and what can be done next.
import type { JSX } from '@solidjs/web';
import { createMemo, For, Show } from 'solid-js';
import { Button } from '../parts/button';
import { duration } from '../parts/format';
import { type DeckTranslator, useT } from '../parts/text';
import { useDeck } from '../store/context';
import { useActions } from './actions';
import type { EndBlock } from './blocks';
import { useFeed, useSession } from './feed-context';
import { Prose } from './prose';
import { PrList } from './prs';
import styles from './report.module.scss';
import { clock, money, tokens } from './words';

const headline = (t: DeckTranslator, block: EndBlock): string => {
  const time = block.measured === null ? undefined : duration(t.locale, block.measured.elapsed_s);
  switch (block.state) {
    case 'done':
      return time === undefined ? t('session.end.done') : t('session.end.doneIn', { time });
    case 'paused':
      return time === undefined ? t('session.end.paused') : t('session.end.pausedAfter', { time });
    case 'blocked':
      return t('session.end.blocked');
    case 'stopped':
      return time === undefined
        ? t('session.end.stopped')
        : t('session.end.stoppedAfter', { time });
  }
};

const Rows = (props: {
  readonly name: string;
  readonly rows: readonly string[];
  readonly bad?: boolean;
  /** Commands, as they were run. */
  readonly machine?: boolean;
}): JSX.Element => (
  <Show when={props.rows.length > 0}>
    <div class={styles.group}>
      <h3 class={[styles.label, { [styles.bad ?? '']: props.bad === true }] as string[]}>
        {props.name}
      </h3>
      <ul class={[styles.rows, { [styles.machine ?? '']: props.machine === true }] as string[]}>
        <For each={props.rows}>{(row) => <li>{row}</li>}</For>
      </ul>
    </div>
  </Show>
);

export function Report(props: { readonly block: EndBlock }): JSX.Element {
  const t = useT();
  const deck = useDeck();
  const { feed, session } = useSession();
  const actions = useActions();
  const measured = () => props.block.measured;
  const facts = createMemo(() => {
    const it = measured();
    return [
      it === null ? undefined : money(t, it.cost_usd, it.cost_estimated === true),
      it === null || it.tokens === 0
        ? undefined
        : t('session.agents.tokens', { tokens: tokens(t, it.tokens) }),
      clock(t.locale, props.block.at, deck.now()),
    ]
      .filter((each) => each !== undefined)
      .join(' · ');
  });
  /** The buttons are for how it stands now, not for a report further up. */
  const last = useFeed(feed, (each) => {
    const { order, block } = each.transcript();
    return order().findLast((key) => block(key)?.kind === 'end' || block(key)?.kind === 'say');
  });
  const current = (): boolean =>
    last() === props.block.key && !['working', 'starting', 'asking'].includes(session().state);
  /** Why it stands still, unless the report says it. */
  const reason = (): string | undefined => {
    const why = session().reason;
    if (why === undefined || props.block.state === 'done' || !current()) return undefined;
    return props.block.report.includes(why) ? undefined : why;
  };
  return (
    <section
      class={[styles.end, { [styles.run ?? '']: props.block.run }] as string[]}
      aria-label={headline(t, props.block)}
    >
      <header class={styles.head}>
        <h2 class={styles.headline}>
          <Show
            when={props.block.state === 'blocked' && current()}
            fallback={headline(t, props.block)}
          >
            <mark class={styles.needs}>{headline(t, props.block)}</mark>
          </Show>
        </h2>
        <span class={styles.facts}>{facts()}</span>
      </header>
      <Show when={reason()}>{(why) => <p class={styles.reason}>{why()}</p>}</Show>
      <Show when={props.block.report}>{(report) => <Prose text={report()} />}</Show>
      <Show when={measured()}>
        {(it) => (
          <>
            <Rows name={t('session.end.failed')} rows={it().failed} bad machine />
            <Show when={it().prs.length > 0}>
              <div class={styles.group}>
                <h3 class={styles.label}>{t('session.rail.prs')}</h3>
                <PrList prs={it().prs} />
              </div>
            </Show>
            <Rows name={t('session.end.verified')} rows={it().verified} machine />
            <Rows name={t('session.end.unknown')} rows={it().unknown} />
            <Rows name={t('session.end.measured')} rows={it().timings ?? []} />
          </>
        )}
      </Show>
      <Show when={current()}>
        <div class={styles.actions}>
          <Show
            when={props.block.state === 'done'}
            fallback={
              <Button kind="primary" onClick={() => actions.goOn()}>
                {t('session.end.goOn')}
              </Button>
            }
          >
            <Show when={props.block.run}>
              <Button kind="primary" onClick={() => actions.again()}>
                {t('session.head.again')}
              </Button>
            </Show>
          </Show>
          <Show when={props.block.run}>
            <Button onClick={() => actions.close()}>{t('session.head.close')}</Button>
          </Show>
        </div>
      </Show>
    </section>
  );
}
