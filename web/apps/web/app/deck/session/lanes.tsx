// Subagents: a line each, what it does now or what it came to. Its own words are a tap away and
// never among main's.
import type { JSX } from '@solidjs/web';
import { Icon } from '@ultimat3/ui';
import { iconChevronRight } from '@ultimat3/ui/icons/chevron-right';
import { createMemo, createSignal, For, Show } from 'solid-js';
import { isRunning } from '../parts/state';
import { useT } from '../parts/text';
import type { AgentsBlock, Lane, ToolCall } from './blocks';
import { Burst, CallWords } from './burst';
import { useBlock, useLane, useSession } from './feed-context';
import styles from './lanes.module.scss';
import { Prose } from './prose';
import { lasted, modelName, tokens } from './words';

const Item = (props: { readonly key: string }): JSX.Element => {
  const block = useBlock(props.key);
  return (
    <>
      <Show when={((it) => (it?.kind === 'text' ? it : undefined))(block())}>
        {(it) => <Prose text={it().text} />}
      </Show>
      <Show when={((it) => (it?.kind === 'tools' ? it : undefined))(block())}>
        {(it) => <Burst block={it()} />}
      </Show>
    </>
  );
};

/** What it does now: its last call that runs, or nothing one could name. */
const Doing = (props: { readonly item: string }): JSX.Element => {
  const t = useT();
  const block = useBlock(props.item);
  const call = (): ToolCall | undefined => {
    const it = block();
    return it?.kind === 'tools' ? it.calls.at(-1) : undefined;
  };
  return (
    <Show when={call()} fallback={t('session.now.writing')}>
      {(it) => <CallWords call={it()} now />}
    </Show>
  );
};

export function LaneRow(props: { readonly key: string }): JSX.Element {
  const lane = useLane(props.key);
  return <Show when={lane()}>{(it) => <LaneView lane={it()} />}</Show>;
}

const LaneView = (props: { readonly lane: Lane }): JSX.Element => {
  const t = useT();
  const [open, setOpen] = createSignal(false);
  const { session } = useSession();
  const over = (): string | undefined => {
    const { at, endedAt, calls } = props.lane;
    // Its lol is gone, and nobody wrote that this one ended with it.
    if (endedAt === null) return isRunning(session()) ? undefined : t('session.call.cut');
    return [
      t('session.agents.done'),
      calls > 0 ? t('session.agents.calls', { count: calls }) : undefined,
      lasted(t, at, endedAt),
    ]
      .filter((each) => each !== undefined)
      .join(' · ');
  };
  return (
    <li class={styles.lane}>
      <button
        type="button"
        class={styles.row}
        aria-expanded={open() ? 'true' : 'false'}
        title={[props.lane.id, props.lane.model, ...props.lane.files].join('\n')}
        onClick={() => setOpen((was) => !was)}
      >
        <span class={[styles.arrow, { [styles.open ?? '']: open() }] as string[]}>
          <Icon glyph={iconChevronRight} />
        </span>
        <span class={styles.name}>{props.lane.id}</span>
        <span class={styles.doing}>
          <Show when={over() === undefined} fallback={over()}>
            <Show when={props.lane.items.at(-1)} keyed fallback={t('session.agents.starts')}>
              {(item) => <Doing item={item} />}
            </Show>
          </Show>
        </span>
      </button>
      <Show when={open()}>
        <div class={styles.inside}>
          <p class={styles.facts}>
            {[
              props.lane.model === '' ? undefined : modelName(props.lane.model),
              t('session.agents.tokens', { tokens: tokens(t, props.lane.tokens) }),
              props.lane.files.join(', ') || undefined,
            ]
              .filter((each) => each !== undefined)
              .join(' · ')}
          </p>
          <For
            each={props.lane.items}
            fallback={<p class={styles.facts}>{t('session.agents.nothing')}</p>}
          >
            {(item) => <Item key={item} />}
          </For>
        </div>
      </Show>
    </li>
  );
};

export function Lanes(props: { readonly block: AgentsBlock }): JSX.Element {
  const t = useT();
  // Named by how many there are: they are told apart by their files, not by a number.
  const label = createMemo(() => t('session.agents.title', { count: props.block.lanes.length }));
  return (
    <ul class={styles.lanes} aria-label={label()}>
      <For each={props.block.lanes}>{(key) => <LaneRow key={key} />}</For>
    </ul>
  );
}
