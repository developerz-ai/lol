// Calls with no word between them: one quiet line, what failed below it, each call on a tap.
import type { JSX } from '@solidjs/web';
import { Icon } from '@ultimat3/ui';
import { iconChevronRight } from '@ultimat3/ui/icons/chevron-right';
import { createMemo, createSignal, For, Show } from 'solid-js';
import { duration } from '../parts/format';
import { asShown } from '../parts/from-relay';
import { useT } from '../parts/text';
import { Wide } from '../parts/wide';
import type { ToolCall, ToolsBlock } from './blocks';
import styles from './burst.module.scss';
import { detailOf, outcomeOf, subjectOf, sumUp, wentWrong } from './calls';
import { useSession } from './feed-context';
import { deeds, verbOf } from './words';

/** Lines of a call shown at once: a file of 2,000 is not read here. */
const LINES = 40;

export const CallWords = (props: {
  readonly call: ToolCall;
  readonly now?: boolean;
}): JSX.Element => {
  const t = useT();
  const { session } = useSession();
  const subject = (): string => asShown(subjectOf(props.call, session().dir));
  const verb = () => verbOf(props.call);
  return (
    <>
      <span class={styles.verb}>
        {props.now === true ? t(`session.now.${verb()}`) : t(`session.one.${verb()}`)}
      </span>
      <Show when={verb() !== 'list' && subject() !== ''}>
        {' '}
        <code class={styles.subject}>{subject()}</code>
      </Show>
    </>
  );
};

const Outcome = (props: { readonly call: ToolCall }): JSX.Element => {
  const t = useT();
  const words = createMemo(() => {
    const { exit, lines, seconds, said } = outcomeOf(props.call);
    const bad = wentWrong(props.call);
    return [
      props.call.state === 'cut' ? t('deck.state.stopped') : undefined,
      props.call.state === 'runs' ? t('session.call.runs') : undefined,
      exit === null ? undefined : t('session.call.exit', { code: exit }),
      bad && exit === null ? said || t('session.call.failed') : undefined,
      lines === null ? undefined : `+${lines[0]} −${lines[1]}`,
      seconds === null || props.call.state === 'runs' ? undefined : duration(t.locale, seconds),
    ].filter((each) => each !== undefined);
  });
  return (
    <Show when={words().length > 0}>
      <span
        class={[styles.outcome, { [styles.bad ?? '']: wentWrong(props.call) }] as string[]}
        title={props.call.summary}
      >
        {words().join(' · ')}
      </span>
    </Show>
  );
};

const Detail = (props: { readonly call: ToolCall }): JSX.Element => {
  const t = useT();
  const detail = createMemo(() => detailOf(props.call));
  const lines = createMemo(() => {
    const it = detail();
    if (it.is === 'change') return it.lines;
    if (it.is === 'command') return it.text.split('\n').map((text) => ({ sign: ' ', text }));
    return it.fields.map(([name, value]) => ({ sign: ' ', text: `${name}: ${value}` }));
  });
  const rest = (): number => Math.max(0, lines().length - LINES);
  return (
    <div class={styles.detail}>
      <Wide class={styles.pre} name={t('session.wide.given')}>
        <For each={lines().slice(0, LINES)}>
          {(line) => (
            <span
              class={
                [
                  styles.line,
                  {
                    [styles.added ?? '']: line.sign === '+',
                    [styles.gone ?? '']: line.sign === '-',
                  },
                ] as string[]
              }
            >
              {detail().is === 'change' ? `${line.sign} ${line.text}` : line.text}
              {'\n'}
            </span>
          )}
        </For>
      </Wide>
      <Show when={rest() > 0}>
        <span class={styles.rest}>{t('session.call.more', { count: rest() })}</span>
      </Show>
      <Show when={props.call.summary}>
        {(summary) => <span class={styles.rest}>{summary()}</span>}
      </Show>
    </div>
  );
};

const Call = (props: { readonly call: ToolCall }): JSX.Element => {
  const [open, setOpen] = createSignal(false);
  return (
    <li class={styles.call}>
      <button
        type="button"
        class={styles.row}
        aria-expanded={open() ? 'true' : 'false'}
        onClick={() => setOpen((was) => !was)}
      >
        <span class={styles.words}>
          <CallWords call={props.call} />
        </span>
        <Outcome call={props.call} />
      </button>
      <Show when={open()}>
        <Detail call={props.call} />
      </Show>
    </li>
  );
};

export function Burst(props: {
  readonly block: ToolsBlock;
  /** Another line on the page says what runs: here is what is over. */
  readonly over?: boolean;
}): JSX.Element {
  const calls = createMemo(() =>
    props.over === true
      ? props.block.calls.filter((call) => call.state !== 'runs')
      : props.block.calls,
  );
  return (
    <Show when={calls().length > 0}>
      <Calls calls={calls()} />
    </Show>
  );
}

const Calls = (props: { readonly calls: readonly ToolCall[] }): JSX.Element => {
  const t = useT();
  const [open, setOpen] = createSignal(false);
  const calls = (): readonly ToolCall[] => props.calls;
  const alone = (): ToolCall | undefined => (calls().length === 1 ? calls()[0] : undefined);
  const wrong = createMemo(() => calls().filter(wentWrong));
  return (
    <div class={styles.burst}>
      <button
        type="button"
        class={styles.row}
        aria-expanded={open() ? 'true' : 'false'}
        title={t('session.call.open')}
        onClick={() => setOpen((was) => !was)}
      >
        <span class={[styles.arrow, { [styles.open ?? '']: open() }] as string[]}>
          <Icon glyph={iconChevronRight} />
        </span>
        <span class={styles.words}>
          <Show when={alone()} fallback={deeds(t, sumUp(calls()))}>
            {(call) => <CallWords call={call()} now={call().state === 'runs'} />}
          </Show>
        </span>
        <Show when={alone()}>{(call) => <Outcome call={call()} />}</Show>
      </button>
      <Show
        when={open()}
        fallback={
          <Show when={calls().length > 1 && wrong().length > 0}>
            <ul class={styles.calls}>
              <For each={wrong()} keyed={(call) => call.key}>
                {(call) => <Call call={call()} />}
              </For>
            </ul>
          </Show>
        }
      >
        <Show
          when={alone()}
          fallback={
            <ul class={styles.calls}>
              <For each={calls()} keyed={(call) => call.key}>
                {(call) => <Call call={call()} />}
              </For>
            </ul>
          }
        >
          {(call) => <Detail call={call()} />}
        </Show>
      </Show>
    </div>
  );
};
