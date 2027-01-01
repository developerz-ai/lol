// The line between two parts of the page that a hand can move: a sidebar as wide as somebody wants
// it. A keyboard moves it with the arrows, and a double press puts it back.

import type { JSX } from '@solidjs/web';
import styles from './splitter.module.scss';

export interface SplitterProps {
  /** What it changes, for the ear. */
  readonly label: string;
  /** The side its part lies on: a pull away from that side makes the part wider. */
  readonly of: 'start' | 'end';
  /** All in rem, so that a reader's larger text widens the parts as well. */
  readonly value: number;
  readonly least: number;
  readonly most: number;
  /** `done`: the hand let go, or a key was pressed: this one is to be kept. */
  readonly onChange: (rem: number, done: boolean) => void;
  /** Back to how it was made. */
  readonly onReset: () => void;
}

const STEP = 1;

const remInPixels = (): number =>
  Number.parseFloat(getComputedStyle(document.documentElement).fontSize) || 16;

export function Splitter(props: SplitterProps): JSX.Element {
  let from: { readonly x: number; readonly value: number } | undefined;
  /** Where the hand has brought it. */
  let to: number | undefined;
  /** Where the end of a line is on the left. */
  const isTurned = (): boolean => document.documentElement.dir === 'rtl';
  const way = (): 1 | -1 => ((props.of === 'start') === isTurned() ? -1 : 1);
  const within = (rem: number): number => Math.min(props.most, Math.max(props.least, rem));
  /** As wide as its part is now: a small window may leave it less than was asked for. */
  const widthOf = (line: HTMLElement): number => {
    const pixels = line.parentElement?.getBoundingClientRect().width ?? 0;
    return pixels > 0 ? pixels / remInPixels() : props.value;
  };
  /** It has moved, or it was only pressed. Where a drag is cut off, nothing says where the hand is. */
  const drop = (): void => {
    if (to !== undefined) props.onChange(to, true);
    from = undefined;
    to = undefined;
  };
  return (
    // biome-ignore lint/a11y/useSemanticElements: an <hr> takes no focus; this is the window splitter
    <div
      class={[styles.splitter, styles[props.of]] as string[]}
      role="separator"
      tabindex={0}
      aria-label={props.label}
      aria-orientation="vertical"
      aria-valuemin={props.least}
      aria-valuemax={props.most}
      aria-valuenow={Math.round(props.value)}
      onPointerDown={(event) => {
        if (event.button !== 0) return;
        from = { x: event.clientX, value: widthOf(event.currentTarget) };
        // The hand may run ahead of it, over a terminal or out of the window.
        event.currentTarget.setPointerCapture(event.pointerId);
      }}
      // No text is marked on the way, and the terminal keeps its keys.
      onMouseDown={(event) => event.preventDefault()}
      onPointerMove={(event) => {
        if (from === undefined || (to === undefined && event.clientX === from.x)) return;
        to = within(from.value + ((event.clientX - from.x) / remInPixels()) * way());
        props.onChange(to, false);
      }}
      onPointerUp={drop}
      onPointerCancel={drop}
      onDblClick={() => props.onReset()}
      onKeyDown={(event) => {
        const step = { ArrowLeft: -STEP, ArrowRight: STEP }[event.key];
        if (step === undefined || event.altKey) return;
        event.preventDefault();
        props.onChange(within(widthOf(event.currentTarget) + step * way()), true);
      }}
    />
  );
}
