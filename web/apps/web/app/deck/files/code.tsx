// The text of a file: its lines with their numbers, in colours. To be read, and to be typed in: both
// look the same, line for line, as the field lies under the same words.

import type { JSX } from '@solidjs/web';
import {
  createEffect,
  createMemo,
  createRenderEffect,
  createSignal,
  For,
  onCleanup,
  onSettled,
  Show,
  untrack,
} from 'solid-js';
import { useT } from '../parts/text';
import styles from './code.module.scss';
import { type Hunk, markOf } from './diff/hunks';
import { createDrawn, type Drawing } from './edit/drawn';
import { Field, type FieldHand } from './edit/field';
import { samesOf, wordsFrom } from './edit/find';
import { FindBar } from './edit/find-bar';
import { createFinding } from './edit/finding';
import { Gutter } from './edit/gutter';
import { type Box, canHighlight, type Highlighted, highlight } from './edit/highlight';
import type { Marked } from './edit/keys';
import { type Part, partsOf } from './edit/parts';
import { createSight } from './edit/sight';
import { Strip } from './edit/strip';
import { columnsOf, type Span } from './edit/where';
import type { LanguageName } from './languages';
import { lineAt, type Painted, type PaintedLine, repaint } from './paint';
import { wordsOf } from './pieces';

/** What whoever shows the text can do with it. */
export interface TextHand {
  /** What scrolls. */
  readonly view: HTMLElement;
  readonly focus: () => void;
  /** Where somebody types: all of it by this text, and one undo has back what was there. */
  readonly replace: (text: string) => void;
  /** Runs this, which may bring another text: what is in sight stays there, and what is marked. */
  readonly still: (run: () => void) => void;
  /** Opens the search, with what is marked. */
  readonly find: () => void;
  readonly findNext: (way: 1 | -1) => void;
  /** To the next change, or the one before; what stood there is shown. Whether there is one. */
  readonly toChange: (way: 1 | -1) => boolean;
}

export interface CodeProps {
  readonly text: string;
  /** Of the file. */
  readonly name: string;
  readonly language: LanguageName | undefined;
  /** What a screen reader calls it. */
  readonly label: string;
  readonly ref: (hand: TextHand) => void;
  /** The number its first line has in the file, where the text begins further down. */
  readonly first?: number | undefined;
  /** Marked, by the same numbers; past the end of the text it is the last one. */
  readonly line?: number | undefined;
  readonly onScroll?: ((event: { readonly currentTarget: HTMLElement }) => void) | undefined;
  /** Somebody types in it. */
  readonly isEdited: boolean;
  /** Something else is shown in its place for now. */
  readonly isHidden?: boolean | undefined;
  /** It was made a moment ago: one goes on behind what was typed for it before it was there. */
  readonly isNew?: true | undefined;
  readonly onType: (text: string) => void;
  /** Begins to edit. Unset for one that can only be read. */
  readonly onEdit?: (() => void) | undefined;
  /** As the last commit has it, and where that differs. */
  readonly was?: string | undefined;
  readonly hunks: readonly Hunk[];
}

/** In letters: so much further than its widest line, at most, a file can be scrolled. */
const STEP = 40;

const widths = new WeakMap<readonly PaintedLine[], number>();
/** In columns, of the widest of them. Those of a part that did not change are not counted again. */
const widthOf = (lines: readonly PaintedLine[]): number => {
  const known = widths.get(lines);
  if (known !== undefined) return known;
  const width = lines.reduce((most, line) => Math.max(most, columnsOf(wordsOf(line))), 0);
  widths.set(lines, width);
  return width;
};

export function Code(props: CodeProps): JSX.Element {
  const t = useT();
  const painted = createMemo((before?: Painted) => repaint(props.text, props.language, before));
  const parts = createMemo((before?: readonly Part[]) => partsOf(painted().lines, before));
  const total = (): number => painted().lines.length;
  /** In steps: with each new width the browser asks every word of the file for its style anew. */
  const widest = createMemo(
    () => Math.ceil(Math.max(0, ...parts().map(({ lines }) => widthOf(lines))) / STEP) * STEP,
  );
  /** So many lines of the file are above this text. */
  const above = (): number => (props.first ?? 1) - 1;
  const marked = createMemo(() =>
    props.line === undefined ? undefined : Math.min(props.line - above(), total()) - 1,
  );
  let view: HTMLElement | undefined;
  let all: HTMLElement | undefined;
  let ruler: HTMLElement | undefined;
  let field: FieldHand | undefined;
  let finder: HTMLInputElement | undefined;

  /** Without an observer everything is in sight. */
  const isBlind = typeof IntersectionObserver !== 'function';
  /** The parts that were in sight by now, or nearly. */
  const [seen, setSeen] = createSignal<ReadonlySet<number>>(new Set());
  const boxes = new Map<number, HTMLElement>();
  const keys = new Map<Element, number>();
  let observer: IntersectionObserver | undefined;
  /** How much of it is in sight, in pixels: the field is no smaller. */
  const [room, setRoom] = createSignal({ across: 0, down: 0 });
  onSettled(() => {
    if (view === undefined) return;
    const element = view;
    const measure = (): void => {
      setRoom({ across: element.clientWidth, down: element.clientHeight });
    };
    measure();
    const sizes = new ResizeObserver(measure);
    sizes.observe(element);
    return () => sizes.disconnect();
  });
  onSettled(() => {
    if (isBlind || view === undefined) return;
    observer = new IntersectionObserver(
      (entries) => {
        const news = entries.filter(({ isIntersecting }) => isIntersecting);
        if (news.length === 0) return;
        for (const { target } of news) observer?.unobserve(target);
        const now = news.flatMap(({ target }) => keys.get(target) ?? []);
        setSeen((was) => new Set([...was, ...now]));
      },
      { root: view, rootMargin: '600px 0px' },
    );
    for (const element of keys.keys()) observer.observe(element);
    return () => observer?.disconnect();
  });

  const sight = createSight(() => ({ view, all, ruler, painted: untrack(painted) }));
  const [caret, setCaret] = createSignal<Marked | undefined>();
  const isEdited = createMemo(() => props.isEdited);
  const wasEdited = createMemo((before?: boolean) => before === true || isEdited());
  /** While somebody types in it. */
  const typed = (): FieldHand | undefined => (untrack(isEdited) ? field : undefined);
  /** Where somebody reads: at what is marked, else at the first line in sight. */
  const reading = (): Marked => {
    const at = sight.marked();
    if (at !== undefined && sight.isIn(at.from)) return at;
    const top = sight.top();
    return { from: top, to: top };
  };
  const place = (): Marked => typed()?.marked() ?? reading();
  let isNew = untrack(() => props.isNew === true);
  const begin = (): Marked => {
    if (!isNew) return reading();
    isNew = false;
    return { from: props.text.length, to: props.text.length };
  };
  const focus = (): void => {
    const field = typed();
    if (field === undefined) view?.focus({ preventScroll: true });
    else field.focus();
  };
  const mark = (span: Span): void => (typed() ?? sight).mark(span);

  const finding = createFinding(
    () => props.text,
    (from, to) => {
      sight.reveal({ from, to }, true);
      // Then there is this one way to see it.
      if (!canHighlight()) sight.mark({ from, to });
    },
  );
  const find = (): void => {
    const at = place();
    const words = wordsFrom(untrack(() => props.text).slice(at.from, at.to));
    if (finder?.isConnected === true) {
      finder.focus();
      finder.select();
    } else finding.open(at.from, words);
  };
  const stopFinding = (): void => {
    const hit = finding.hits()[finding.front() ?? -1];
    const { length } = finding.words();
    finding.close();
    finder = undefined;
    focus();
    // Whoever goes on typing does so there.
    if (hit !== undefined) mark({ from: hit, to: hit + length });
  };
  /** Pressed twice: the same word is marked wherever it is. */
  const [same, setSame] = createSignal('');
  const spansOf = (starts: readonly number[], length: number): readonly Span[] =>
    starts.map((from) => ({ from, to: from + length }));
  const lights = createMemo((): Readonly<Record<Highlighted, readonly Span[]>> => {
    const { length } = finding.words();
    const hits = spansOf(finding.hits(), length);
    const front = hits[finding.front() ?? -1];
    return {
      'lol-find': hits.filter((hit) => hit !== front),
      'lol-front': front === undefined ? [] : [front],
      'lol-same': spansOf(samesOf(props.text, same()), same().length),
    };
  });
  // The words of a part are others once it has its colours, or is changed: they are marked anew.
  createEffect(
    () => ({ lights: lights(), parts: parts(), seen: seen(), starts: painted().starts }),
    ({ lights: all, parts: drawn, seen: now, starts }) => {
      const shown = drawn.flatMap(({ key, from, lines }): readonly Box[] => {
        const element = boxes.get(key);
        if (element === undefined || !(isBlind || now.has(key))) return [];
        const to = starts[from + lines.length] ?? Number.POSITIVE_INFINITY;
        return [{ element, from: starts[from] ?? 0, to }];
      });
      for (const [name, spans] of Object.entries(all)) highlight(name as Highlighted, shown, spans);
    },
  );
  onCleanup(() => {
    for (const name of ['lol-find', 'lol-front', 'lol-same'] as const) highlight(name, [], []);
  });

  /** The change that is looked at: what it was tells it from the others, wherever it is by now. */
  const [asked, setAsked] = createSignal<Hunk | undefined>();
  const open = createMemo((): number | undefined => {
    const was = asked()?.was;
    if (was === undefined) return undefined;
    const at = props.hunks.findIndex((one) => one.was[0] === was[0] && one.was[1] === was[1]);
    return at < 0 ? undefined : at;
  });
  const lineStart = (line: number): number => painted().starts[line] ?? props.text.length;
  const goTo = (hunk: Hunk): void => {
    const at = lineStart(hunk.now[0]);
    sight.reveal({ from: at, to: at }, true);
  };
  const toChange = (way: 1 | -1): boolean => {
    const { hunks } = props;
    const now = open();
    const line = lineAt(painted().starts, place().from);
    const near = way > 0 ? hunks.findIndex((one) => one.now[1] >= line) : -1;
    const before = hunks.findLastIndex((one) => one.now[0] < line);
    const at = now === undefined ? (way > 0 ? near : before) : now + way;
    const hunk = hunks[at];
    if (hunk === undefined) return false;
    goTo(hunk);
    setAsked(hunk);
    // What was shown of the one before goes, and the keys with it.
    if (markOf(hunk).kind === 'added') focus();
    return true;
  };
  /** Answers whether there was something to close. */
  const closeOne = (): boolean => {
    if (open() !== undefined) setAsked(undefined);
    else if (finding.isOpen()) stopFinding();
    else return false;
    return true;
  };

  /**
   * All of its text is on the page at once, to be searched and copied. The colours, an element for
   * each word, come as it is scrolled to: a large file has more of them than a page can take.
   */
  const show = (part: () => Part): JSX.Element => {
    const key = untrack(() => part().key);
    const lines = createMemo(() => part().lines);
    const end = createMemo(() => part().end);
    const isSeen = createMemo(() => isBlind || seen().has(key));
    /** Of its own lines the one that is marked. */
    const markedIn = createMemo((): number | undefined => {
      const at = (marked() ?? -1) - part().from;
      return at >= 0 && at < part().lines.length ? at : undefined;
    });
    let element: HTMLElement | undefined;
    let draw: ((drawing: Drawing) => void) | undefined;
    const drawing = (): Drawing => ({ lines: lines(), end: end(), isColoured: isSeen() });
    // With the page itself and not after it: what is marked in these words is marked then.
    createRenderEffect(drawing, (next) => draw?.(next));
    onCleanup(() => {
      boxes.delete(key);
      if (element === undefined) return;
      keys.delete(element);
      observer?.unobserve(element);
    });
    return (
      <span
        class={styles.part}
        style={{ '--lines': `${part().lines.length}`, '--at': `${markedIn() ?? 0}` }}
        data-n={part()
          .lines.map((_, n) => above() + part().from + n + 1)
          .join('\n')}
        data-marked={markedIn() === undefined ? undefined : 'true'}
        ref={(own) => {
          element = own;
          keys.set(own, key);
          observer?.observe(own);
        }}
      >
        <span
          ref={(own) => {
            boxes.set(key, own);
            // Its words are there with it: a part that comes later may have no other turn.
            draw = createDrawn(own, styles);
            draw(untrack(drawing));
          }}
          class={styles.lines}
        />
      </span>
    );
  };
  return (
    <div
      class={styles.view}
      hidden={props.isHidden === true}
      style={{
        '--across': `${room().across}px`,
        '--down': `${room().down}px`,
        '--digits': `${String(above() + total()).length}`,
        '--widest': `${widest()}`,
      }}
    >
      {/* A key scrolls what has the focus; while somebody types that is the field. */}
      <section
        ref={(element) => {
          view = element;
          element.addEventListener('keydown', (event) => {
            if (event.key === 'Escape' && !event.defaultPrevented && closeOne())
              event.preventDefault();
          });
          props.ref({
            ...{ view: element, focus, find, toChange, still: sight.still },
            replace: (text) => field?.replace(text),
            findNext: (way) => {
              if (finding.isOpen()) finding.step(way);
              else find();
            },
          });
        }}
        class={styles.code}
        tabindex={props.isEdited ? -1 : 0}
        // The whole file is called by its path: this is what is written in it.
        aria-label={t('edit.textOf', { name: props.name })}
        onScroll={(event) => props.onScroll?.(event)}
        onPointerDown={() => setSame('')}
        onDblClick={() => {
          if (!props.isEdited) setSame(sight.words().trim());
        }}
      >
        <div class={styles.sheet}>
          <Show when={isEdited() && caret()}>
            {(now) => (
              <div
                class={styles.here}
                style={{ '--at': `${lineAt(painted().starts, now().to)}` }}
              />
            )}
          </Show>
          <Show when={wasEdited()}>
            <Field
              isHidden={!isEdited()}
              text={props.text}
              name={props.name}
              label={props.label}
              language={props.language}
              total={total()}
              begin={begin}
              ref={(hand) => {
                field = hand;
              }}
              onType={props.onType}
              onCaret={(now, isTyped) => {
                setCaret(now);
                if (isTyped) sight.reveal({ from: now.to, to: now.to }, false);
              }}
              onPage={sight.page}
              onEscape={closeOne}
            />
          </Show>
          <Show when={props.hunks.length > 0}>
            <Gutter
              hunks={props.hunks}
              was={props.was ?? ''}
              language={props.language}
              open={open()}
              onOpen={(at) => setAsked(at === undefined ? undefined : props.hunks[at])}
              onLeave={focus}
            />
          </Show>
          <pre
            ref={(element) => {
              all = element;
            }}
            class={styles.all}
            data-text
            aria-hidden={props.isEdited ? 'true' : undefined}
          >
            <For each={parts()} keyed={(part) => part.key}>
              {show}
            </For>
          </pre>
          <span
            ref={(element) => {
              ruler = element;
            }}
            class={styles.ruler}
            aria-hidden="true"
          />
        </div>
      </section>
      <Show when={props.hunks.length > 0}>
        <Strip hunks={props.hunks} total={total()} onGo={goTo} />
      </Show>
      <Show when={finding.isOpen()}>
        <FindBar
          finding={finding}
          ref={(element) => {
            finder = element;
          }}
          onClose={stopFinding}
        />
      </Show>
    </div>
  );
}
