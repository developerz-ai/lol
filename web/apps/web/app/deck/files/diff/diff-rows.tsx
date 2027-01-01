// The lines of the view of the changes. A row stays the same element while the text around it
// changes: its numbers and its words are written anew, and only where they are others.

import type { JSX } from '@solidjs/web';
import { Icon } from '@ultimat3/ui';
import { iconUndo2 } from '@ultimat3/ui/icons/undo-2';
import { iconUnfoldVertical } from '@ultimat3/ui/icons/unfold-vertical';
import { createMemo, createSignal, For, Match, onCleanup, Show, Switch } from 'solid-js';
import { Button } from '../../parts/button';
import { useT } from '../../parts/text';
import type { PaintedLine } from '../paint';
import { piecesOf } from '../pieces';
import styles from './diff.module.scss';
import type { Hunk, Lines } from './hunks';
import type { Near } from './near';
import { type Chunk, type Part, type Row, type Words, wordsIn } from './rows';
import { wordsOf } from './words';

type Side = 'was' | 'now';

/** One of the two texts. */
export interface Text {
  readonly lines: () => readonly string[];
  readonly painted: () => readonly PaintedLine[];
  /** Its last line has no end. */
  readonly isCut: () => boolean;
}

/** What each row has to know of the whole. */
export interface Texts {
  readonly was: Text;
  readonly now: Text;
  readonly isWide: () => boolean;
  /** All of it is new, or gone: there is one text, and it has one number a line. */
  readonly isOne: () => boolean;
  /** As many figures have room in a number. */
  readonly digits: () => number;
  readonly near: Near;
}

const SIGNS = { same: undefined, none: undefined, gone: '−', new: '+' } as const;

const isEqual = (one: readonly Words[], other: readonly Words[]): boolean =>
  one.length === other.length &&
  one.every(({ isOther, pieces }, n) => {
    const beside = other[n];
    return (
      beside?.isOther === isOther &&
      beside.pieces.length === pieces.length &&
      pieces.every((piece, k) => piece.every((part, i) => part === beside.pieces[k]?.[i]))
    );
  });

/** A line of one of the texts, or nothing where the other one has a line and this one has none. */
function Line(props: {
  readonly texts: Texts;
  readonly row: Row;
  readonly side: Side;
  readonly numbers: string;
}): JSX.Element {
  const t = useT();
  const line = (): number | undefined => props.row[props.side];
  const is = (): keyof typeof SIGNS => {
    if (props.row.isSame) return 'same';
    if (line() === undefined) return 'none';
    return props.side === 'was' ? 'gone' : 'new';
  };
  /** Of two versions of a line both, as they are read. */
  const versions = (): readonly [was: string, now: string] | undefined => {
    const { pair } = props.row;
    if (pair === undefined) return undefined;
    return [props.texts.was.lines()[pair[0]] ?? '', props.texts.now.lines()[pair[1]] ?? ''];
  };
  const words = createMemo(
    (): readonly Words[] => {
      const both = versions();
      const others = both && wordsOf(...both);
      const painted = props.texts[props.side].painted()[line() ?? -1];
      return wordsIn(painted ?? [], others?.[props.side] ?? []);
    },
    { equals: isEqual },
  );
  /** Nothing else is another in it, so it has to be said. */
  const isCut = (): boolean => {
    const both = versions();
    const text = props.texts[props.side];
    return both !== undefined && both[0] === both[1] && text.isCut();
  };
  return (
    <div class={styles.line} data-is={is()} data-side={props.side} data-n={props.numbers}>
      <Show when={SIGNS[is()]}>{(sign) => <span class={styles.sign}>{sign()}</span>}</Show>
      <span class={styles.text}>
        {
          // An empty line is copied as one.
          words().length === 0
            ? '\n'
            : words().map(({ isOther, pieces }) =>
                isOther ? <span class={styles.other}>{piecesOf(pieces)}</span> : piecesOf(pieces),
              )
        }
        <Show when={isCut()}>
          <span class={styles.cut}>{t('diff.cut')}</span>
        </Show>
      </span>
    </div>
  );
}

function RowView(props: { readonly texts: Texts; readonly row: Row }): JSX.Element {
  const number = (line: number | undefined): string =>
    (line === undefined ? '' : String(line + 1)).padStart(props.texts.digits());
  const numbers = (): string => {
    const { was, now } = props.row;
    return props.texts.isOne() ? number(was ?? now) : `${number(was)}  ${number(now)}`;
  };
  return (
    <Show
      when={props.texts.isWide()}
      fallback={
        <Line
          texts={props.texts}
          row={props.row}
          side={props.row.now === undefined ? 'was' : 'now'}
          numbers={numbers()}
        />
      }
    >
      <div class={styles.pair}>
        <Line texts={props.texts} row={props.row} side="was" numbers={number(props.row.was)} />
        <Line texts={props.texts} row={props.row} side="now" numbers={number(props.row.now)} />
      </div>
    </Show>
  );
}

/** Rows that are drawn together, once they are near. */
function ChunkView(props: {
  readonly texts: Texts;
  readonly chunk: Chunk;
  readonly onNear?: (() => void) | undefined;
}): JSX.Element {
  const [isNear, setNear] = createSignal(false, { ownedWrite: true });
  let forget: (() => void) | undefined;
  onCleanup(() => forget?.());
  const plain = (side: Side): string =>
    props.chunk.rows.map((row) => props.texts[side].lines()[row[side] ?? -1] ?? '').join('\n');
  const single = (): string =>
    props.chunk.rows
      .map(({ was = -1, now }) =>
        now === undefined ? props.texts.was.lines()[was] : props.texts.now.lines()[now],
      )
      .join('\n');
  return (
    <div
      class={styles.chunk}
      style={{ '--lines': `${props.chunk.rows.length}` }}
      data-chunk
      ref={(element) => {
        forget = props.texts.near.wait(element, () => {
          setNear(true);
          props.onNear?.();
        });
      }}
    >
      <Show
        when={isNear()}
        fallback={
          <Show when={props.texts.isWide()} fallback={<div class={styles.plain}>{single()}</div>}>
            <div class={styles.pair}>
              <div class={styles.plain}>{plain('was')}</div>
              <div class={styles.plain}>{plain('now')}</div>
            </div>
          </Show>
        }
      >
        <For each={props.chunk.rows} keyed={(row) => row.key}>
          {(row) => <RowView texts={props.texts} row={row()} />}
        </For>
      </Show>
    </div>
  );
}

/** What can be done with a change, and with a fold. */
export interface Deeds {
  readonly onRevert: ((hunk: Hunk) => void) | undefined;
  readonly onLine: ((line: number) => void) | undefined;
  readonly onOpen: (lines: Lines) => void;
  /** Where a change is on the page, until it goes. */
  readonly at: (hunk: Hunk, element: HTMLElement | undefined) => void;
}

function HunkView(props: {
  readonly texts: Texts;
  readonly deeds: Deeds;
  readonly hunk: Hunk;
  readonly chunks: readonly Chunk[];
  readonly name: string;
  readonly isCurrent: boolean;
}): JSX.Element {
  const t = useT();
  // Its name and its buttons come with its first lines: there can be thousands of changes, and all
  // of their names are other ones when there is one more.
  const [isNear, setNear] = createSignal(false, { ownedWrite: true });
  /** Where it begins in the text now; past its end, what was there is gone from the end. */
  const line = (): number =>
    Math.max(1, Math.min(props.hunk.now[0] + 1, props.texts.now.lines().length));
  onCleanup(() => props.deeds.at(props.hunk, undefined));
  return (
    <section
      class={styles.hunk}
      aria-label={isNear() ? props.name : undefined}
      aria-current={isNear() && props.isCurrent ? 'true' : undefined}
      ref={(element) => props.deeds.at(props.hunk, element)}
    >
      <Show when={isNear() && (props.deeds.onLine ?? props.deeds.onRevert) !== undefined}>
        <div class={styles.head}>
          <div class={styles.tools}>
            <Show when={props.deeds.onLine}>
              {(go) => (
                <Button small kind="quiet" onClick={() => go()(line())}>
                  {t('diff.line', { line: line() })}
                </Button>
              )}
            </Show>
            <Show when={props.deeds.onRevert}>
              {(revert) => (
                <Button small kind="quiet" icon={iconUndo2} onClick={() => revert()(props.hunk)}>
                  {t('diff.rollBack')}
                </Button>
              )}
            </Show>
          </div>
        </div>
      </Show>
      <For each={props.chunks} keyed={(chunk) => chunk.key}>
        {(chunk) => <ChunkView texts={props.texts} chunk={chunk()} onNear={() => setNear(true)} />}
      </For>
    </section>
  );
}

const only = <K extends Part['kind']>(
  part: Part,
  kind: K,
): Extract<Part, { kind: K }> | undefined =>
  part.kind === kind ? (part as Extract<Part, { kind: K }>) : undefined;

/** A change, the lines around one, or a fold. */
export function PartView(props: {
  readonly texts: Texts;
  readonly deeds: Deeds;
  readonly part: Part;
  /** Of a change, for the ear. */
  readonly name: (hunk: Hunk) => string;
  readonly isCurrent: (hunk: Hunk) => boolean;
}): JSX.Element {
  const t = useT();
  return (
    <Switch>
      <Match when={only(props.part, 'hunk')}>
        {(part) => (
          <HunkView
            texts={props.texts}
            deeds={props.deeds}
            hunk={part().hunk}
            chunks={part().chunks}
            name={props.name(part().hunk)}
            isCurrent={props.isCurrent(part().hunk)}
          />
        )}
      </Match>
      <Match when={only(props.part, 'same')}>
        {(part) => <ChunkView texts={props.texts} chunk={part()} />}
      </Match>
      <Match when={only(props.part, 'fold')}>
        {(part) => (
          <button
            type="button"
            class={styles.fold}
            onClick={() => props.deeds.onOpen(part().lines)}
          >
            <Icon glyph={iconUnfoldVertical} />
            <span>{t('diff.same', { count: part().lines[1] - part().lines[0] })}</span>
          </button>
        )}
      </Match>
    </Switch>
  );
}
