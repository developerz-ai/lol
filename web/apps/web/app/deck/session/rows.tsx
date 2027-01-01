// One block of the transcript, by its kind: the user's line, words, calls, agents, small marks,
// the report.
import type { JSX } from '@solidjs/web';
import { createMemo, createSignal, For, Match, Show, Switch } from 'solid-js';
import { Button } from '../parts/button';
import { type DeckTranslator, useT } from '../parts/text';
import { Wide } from '../parts/wide';
import { useDeck } from '../store/context';
import type { AnswersBlock, Block, Mark, MarkBlock, SayBlock } from './blocks';
import { Burst } from './burst';
import { useBlock, useSession } from './feed-context';
import { Lanes } from './lanes';
import { Prose } from './prose';
import { Report } from './report';
import styles from './rows.module.scss';
import { clock, lasted, tokens } from './words';

/** The kinds of work a line can start, and what is said with it. */
const COMMAND = /^\/(goal|feature|planx|init)\b\s*/;

export const Said = (props: {
  readonly text: string;
  /** What stands where the time does, for one that is still on its way. */
  readonly note: string;
}): JSX.Element => {
  const t = useT();
  const command = createMemo(() => COMMAND.exec(props.text)?.[1] as 'goal' | undefined);
  const words = (): string => props.text.replace(COMMAND, '');
  return (
    <div class={styles.say}>
      <p class={styles.sayText}>
        <Show when={command()}>
          {(name) => <span class={styles.command}>{t(`session.say.${name()}`)}</span>}
        </Show>
        {words()}
      </p>
      <span class={styles.time}>{props.note}</span>
    </div>
  );
};

const Say = (props: { readonly block: SayBlock }): JSX.Element => {
  const t = useT();
  const deck = useDeck();
  return <Said text={props.block.text} note={clock(t.locale, props.block.at, deck.now())} />;
};

const Answers = (props: { readonly block: AnswersBlock }): JSX.Element => {
  const t = useT();
  return (
    <dl class={styles.answers}>
      <For each={props.block.answers}>
        {(answer) => (
          <div class={styles.answer}>
            <dt>{answer.q}</dt>
            <dd>
              {answer.answer}
              <Show when={!answer.byUser}>
                <span class={styles.by}> {t('session.answers.default')}</span>
              </Show>
            </dd>
          </div>
        )}
      </For>
    </dl>
  );
};

/** Lines and columns as lol drew them: `/status`, what a `!command` printed. */
const isTable = (text: string): boolean => text.trim().includes('\n');

/** A mark in a sentence; what it lists stands below. */
export const markWords = (t: DeckTranslator, mark: Mark, at: number, now: number): string => {
  switch (mark.is) {
    case 'judge':
      if (mark.met) return t('session.mark.met');
      return mark.waits ? t('session.mark.waits') : t('session.mark.notMet');
    case 'pulse':
      return '';
    case 'compact':
      return t('session.mark.compact', {
        before: tokens(t, mark.before),
        after: tokens(t, mark.after),
      });
    case 'wait': {
      const { provider, why } = mark;
      if (mark.answered === null) return t('session.mark.waiting', { provider, why });
      return mark.answered
        ? t('session.mark.answered', { provider, why, time: lasted(t, at, mark.until ?? at) })
        : t('session.mark.gaveUp', { provider, why });
    }
    case 'park':
      return mark.until === null
        ? t('session.mark.park')
        : t('session.mark.parkUntil', { time: clock(t.locale, mark.until, now) });
    case 'notice':
      return isTable(mark.text) ? '' : mark.text;
    case 'again':
      return t('session.mark.again', { version: mark.lol });
    case 'fresh':
      return t('session.mark.fresh');
    case 'bye':
      return t('session.mark.bye');
  }
};

const Pulse = (props: { readonly mark: Extract<Mark, { is: 'pulse' }> }): JSX.Element => {
  const t = useT();
  const rows = (): readonly (readonly [string, readonly string[]])[] =>
    (
      [
        [t('session.mark.pulse.done'), props.mark.done],
        [t('session.mark.pulse.now'), props.mark.now],
        [t('session.mark.pulse.next'), props.mark.next],
      ] as const
    ).filter(([, items]) => items.length > 0);
  return (
    <dl class={styles.pulse}>
      <For each={rows()}>
        {([name, items]) => (
          <div>
            <dt>{name}</dt>
            <dd>{items.join(' · ')}</dd>
          </div>
        )}
      </For>
    </dl>
  );
};

/** Rows shown before one asks for the rest. */
const SHORT = 24;

const Table = (props: { readonly text: string }): JSX.Element => {
  const t = useT();
  const [all, setAll] = createSignal(false);
  const lines = createMemo(() => props.text.replace(/^\n+|\s+$/g, '').split('\n'));
  const rest = (): number => (all() ? 0 : Math.max(0, lines().length - SHORT));
  return (
    <>
      <Wide class={styles.table} name={t('session.wide.table')}>
        {lines()
          .slice(0, all() ? undefined : SHORT)
          .join('\n')}
      </Wide>
      <Show when={rest() > 0}>
        <Button small kind="quiet" onClick={() => setAll(true)}>
          {t('session.mark.more', { count: rest() })}
        </Button>
      </Show>
    </>
  );
};

const MarkRow = (props: { readonly block: MarkBlock }): JSX.Element => {
  const t = useT();
  const deck = useDeck();
  const mark = (): Mark => props.block.mark;
  const pulse = createMemo(() => ((it) => (it.is === 'pulse' ? it : undefined))(mark()));
  const table = createMemo(() =>
    ((it) => (it.is === 'notice' && isTable(it.text) ? it.text : undefined))(mark()),
  );
  const gaps = (): readonly string[] => ((it) => (it.is === 'judge' ? it.gaps : []))(mark());
  const cuts = (): boolean => mark().is === 'fresh' || mark().is === 'again';
  return (
    <div class={[styles.mark, { [styles.cut ?? '']: cuts() }] as string[]}>
      <div class={styles.markText}>
        <Show when={pulse()} fallback={markWords(t, mark(), props.block.at, deck.now())}>
          {(it) => <Pulse mark={it()} />}
        </Show>
        <Show when={table()}>{(text) => <Table text={text()} />}</Show>
        <Show when={gaps().length > 0}>
          <ul class={styles.gaps}>
            <For each={gaps()}>{(gap) => <li>{gap}</li>}</For>
          </ul>
        </Show>
      </div>
      <span class={styles.time}>{clock(t.locale, props.block.at, deck.now())}</span>
    </div>
  );
};

const kind = <K extends Block['kind']>(
  block: Block | undefined,
  is: K,
): Extract<Block, { kind: K }> | undefined =>
  block?.kind === is ? (block as Extract<Block, { kind: K }>) : undefined;

export function Row(props: { readonly key: string }): JSX.Element {
  const { session } = useSession();
  const block = useBlock(props.key);
  return (
    <Switch>
      <Match when={kind(block(), 'text')}>{(it) => <Prose text={it().text} />}</Match>
      <Match when={kind(block(), 'tools')}>
        {(it) => <Burst block={it()} over={session().state === 'working'} />}
      </Match>
      <Match when={kind(block(), 'say')}>{(it) => <Say block={it()} />}</Match>
      <Match when={kind(block(), 'agents')}>{(it) => <Lanes block={it()} />}</Match>
      <Match when={kind(block(), 'mark')}>{(it) => <MarkRow block={it()} />}</Match>
      <Match when={kind(block(), 'answers')}>{(it) => <Answers block={it()} />}</Match>
      <Match when={kind(block(), 'end')}>{(it) => <Report block={it()} />}</Match>
    </Switch>
  );
}
