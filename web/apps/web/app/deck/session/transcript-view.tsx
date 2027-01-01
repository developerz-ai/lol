// The transcript on the screen: a window of its blocks that moves with the reader, the end in
// sight while they follow it, one tap back to it when not.
import type { JSX } from '@solidjs/web';
import { Icon } from '@ultimat3/ui';
import { iconArrowDown } from '@ultimat3/ui/icons/arrow-down';
import type { Problem } from '@web/protocol';
import { createMemo, createSignal, For, onCleanup, onFlush, onSettled, Show } from 'solid-js';
import { Button } from '../parts/button';
import { LOW } from '../parts/media';
import { useT } from '../parts/text';
import { earlierOf } from './feed';
import { useSession } from './feed-context';
import { Row, Said } from './rows';
import { createScroller, type Scroller, type ScrollRow } from './scroller';
import { type Scrolls, scrollsOf } from './scrolls';
import type { Change } from './transcript';
import styles from './transcript-view.module.scss';
import * as at from './window';

export interface TranscriptHandle {
  toEnd(): void;
}

export interface TranscriptViewProps {
  /** Below the last block, and scrolled with it: a question, what lol does now. */
  readonly children: JSX.Element;
  readonly empty: JSX.Element;
  readonly ref: (handle: TranscriptHandle) => void;
}

/** What the button back to the end says. */
type Away = 'no' | 'end' | 'new';

export function TranscriptView(props: TranscriptViewProps): JSX.Element {
  const t = useT();
  const { feed, session } = useSession();
  const [order, setOrder] = createSignal(feed.transcript().order());
  const [sent, setSent] = createSignal(feed.sent());
  const [ready, setReady] = createSignal(feed.ready());
  const [drawn, setDrawn] = createSignal(at.FIRST);
  const [away, setAway] = createSignal<Away>('no');
  const [loading, setLoading] = createSignal(false);
  const [trouble, setTrouble] = createSignal<Problem | undefined>();
  const keys = createMemo(() => {
    const { start, end } = at.rangeOf(drawn(), order().length);
    return order().slice(start, end);
  });
  const atStart = (): boolean => drawn().top >= order().length;

  let box: HTMLDivElement | undefined;
  let list: HTMLOListElement | undefined;
  let scroller: Scroller | undefined;
  let scrolls: Scrolls | undefined;
  /** What is drawn now, ahead of the signals: several changes may come before one is drawn. */
  let length = feed.transcript().order().length;
  let view = at.FIRST;

  const show = (next: at.Window): void => {
    view = next;
    setDrawn(next);
    onFlush(settle);
  };

  const older = async (): Promise<void> => {
    if (loading()) return;
    setLoading(true);
    setTrouble(undefined);
    setTrouble(await earlierOf(feed));
    setLoading(false);
  };

  /** Blocks for the reader to come to, before they do. */
  const fill = (): void => {
    if (scroller === undefined) return;
    const now = scroller.box();
    if (now.height === 0) return;
    if (view.bottom > 0 && at.nearEnd(now)) show(at.down(view));
    else if (at.nearTop(now)) {
      if (view.top < length) show(at.up(view, length));
      else if (feed.ready() && feed.more() && trouble() === undefined) void older();
    }
  };

  /** The block of a run that ended, when it is the last. */
  const report = (): { readonly key: string; readonly row: ScrollRow } | undefined => {
    const { order: all, block } = feed.transcript();
    const key = all().at(-1);
    const end = key === undefined ? undefined : block(key);
    const row = list?.lastElementChild;
    if (key === undefined || end?.kind !== 'end' || !end.run || !(row instanceof HTMLElement)) {
      return undefined;
    }
    return row.dataset.key === key ? { key, row } : undefined;
  };

  const look = (news: boolean): void => {
    if (scroller === undefined) return;
    const far = at.distance(scroller.box()) > scroller.box().height / 2 || view.bottom > 0;
    setAway((was) => {
      if (scroller?.pinned() === true || (!far && !news)) return far ? was : 'no';
      return news || was === 'new' ? 'new' : 'end';
    });
  };

  const settle = (): void => {
    if (scroller === undefined || scrolls?.isAway() === true) return;
    scroller.settle(report());
    look(false);
    fill();
  };

  const onChange = (change: Change): void => {
    setReady(feed.ready());
    setSent(feed.sent());
    if (change.order) {
      const next = feed.transcript().order();
      // Whatever began anew begins at its end.
      if (!feed.ready() || (change.touched === null && next.length === 0)) view = at.FIRST;
      else if (change.touched !== null) {
        const held = scroller?.pinned() ?? true;
        view = at.grown(view, next.length - length, held);
        if (!held && next.length > length) look(true);
      }
      length = next.length;
      setOrder(next);
      setDrawn(view);
    }
    onFlush(settle);
  };
  onCleanup(feed.listen(onChange));
  const scrolled = (): void => {
    if (scrolls?.isAway() === true) return;
    scroller?.moved();
    look(false);
    fill();
  };

  onSettled(() => {
    if (box === undefined || list === undefined) return;
    const [own, rows] = [box, list];
    const page = own.closest<HTMLElement>('main');
    const low = matchMedia(LOW);
    const by = scrollsOf(own, page, () => !low.matches || own.closest('[data-flows]') === null);
    scrolls = by;
    by.look();
    scroller = createScroller(by, () => rows.children as unknown as ArrayLike<ScrollRow>);
    // The keyboard of a phone, a longer draft, a question: the box or what is in it changes size.
    const sizes = new ResizeObserver(() => {
      if (by.look()) scroller?.returned();
      settle();
    });
    sizes.observe(own);
    for (const child of own.children) sizes.observe(child);
    if (page !== null) sizes.observe(page);
    page?.addEventListener('scroll', scrolled, { passive: true });
    settle();
    return () => {
      sizes.disconnect();
      page?.removeEventListener('scroll', scrolled);
    };
  });

  props.ref({
    toEnd: () => {
      if (view.bottom > 0) show(at.FIRST);
      onFlush(() => {
        scroller?.toEnd();
        look(false);
        fill();
      });
    },
  });
  const back = (): void => {
    if (view.bottom > 0) show(at.FIRST);
    onFlush(() => {
      scroller?.toEnd();
      setAway('no');
      box?.focus({ preventScroll: true });
    });
  };
  const words = (): string => {
    if (session().state === 'asking') return t('session.log.asks');
    return away() === 'new' ? t('session.log.new') : t('session.log.end');
  };

  return (
    <div class={styles.view}>
      <section
        ref={(el) => {
          box = el as HTMLDivElement;
        }}
        class={styles.box}
        aria-label={t('session.log.label')}
        tabindex="0"
        onScroll={scrolled}
      >
        <div class={styles.inside}>
          <div class={styles.top}>
            <Show
              when={trouble()}
              fallback={
                <Show when={loading() || !ready()}>
                  {ready() ? t('session.log.earlier') : t('session.log.loading')}
                </Show>
              }
            >
              {(why) => (
                <>
                  {why().message}{' '}
                  <Button small onClick={() => void older()}>
                    {t('session.log.again')}
                  </Button>
                </>
              )}
            </Show>
            <Show when={ready() && order().length > 0 && atStart() && !feed.more() && !loading()}>
              {t('session.log.begin')}
            </Show>
          </div>
          <ol
            class={styles.list}
            ref={(el) => {
              list = el;
            }}
          >
            <For each={keys()}>
              {(key) => (
                <li
                  class={styles.row}
                  data-key={key}
                  data-kind={feed.transcript().block(key)?.kind}
                >
                  <Row key={key} />
                </li>
              )}
            </For>
          </ol>
          <For each={sent()}>{(line) => <Said text={line} note={t('session.log.sending')} />}</For>
          <Show when={ready() && order().length === 0 && sent().length === 0}>{props.empty}</Show>
          {props.children}
        </div>
      </section>
      <Show when={away() !== 'no'}>
        <button
          type="button"
          class={[styles.back, { [styles.asks ?? '']: session().state === 'asking' }] as string[]}
          onClick={back}
        >
          <Icon glyph={iconArrowDown} />
          {words()}
        </button>
      </Show>
    </div>
  );
}
