// The text of a file to read: its lines with their numbers, in colours.

import type { JSX } from '@solidjs/web';
import { createMemo, createSignal, For, onSettled } from 'solid-js';
import styles from './files.module.scss';
import type { LanguageName } from './languages';
import { type PaintedLine, paint } from './paint';

/** Lines that are laid out, and get their colours, together. */
const PART = 80;

interface Part {
  /** The number of the line before it. */
  readonly from: number;
  readonly lines: readonly PaintedLine[];
  /** The next line begins after it. */
  readonly end: '\n' | '';
}

const partsOf = (lines: readonly PaintedLine[]): readonly Part[] =>
  Array.from({ length: Math.ceil(lines.length / PART) }, (_, n) => ({
    from: n * PART,
    lines: lines.slice(n * PART, (n + 1) * PART),
    end: (n + 1) * PART < lines.length ? '\n' : '',
  }));

const plain = (line: PaintedLine): string => line.map(([, words]) => words).join('');

/** In letters; a tab is as wide as two. */
const widest = (text: string): number =>
  text.split('\n').reduce((most, line) => {
    const tabs = line.length > most / 2 ? (line.match(/\t/g)?.length ?? 0) : 0;
    return Math.max(most, line.length + tabs);
  }, 0);

export function Code(props: {
  readonly text: string;
  readonly language: LanguageName | undefined;
  /** What a screen reader calls it. */
  readonly label: string;
  readonly ref: (element: HTMLElement) => void;
  /** Marked; past the end of the text it is the last one. */
  readonly line?: number | undefined;
  readonly onScroll?: ((event: { readonly currentTarget: HTMLElement }) => void) | undefined;
}): JSX.Element {
  const lines = createMemo(() => paint(props.text, props.language));
  const marked = createMemo(() =>
    props.line === undefined ? undefined : Math.min(props.line, lines().length) - 1,
  );
  /** Of its own lines the one that is marked. */
  const markIn = ({ from, lines: own }: Part): number | undefined => {
    const at = (marked() ?? -1) - from;
    return at >= 0 && at < own.length ? at : undefined;
  };
  /** Without an observer everything is in sight. */
  const isBlind = typeof IntersectionObserver !== 'function';
  /** What a part does when it is about to be seen. */
  const waiting = new Map<Element, () => void>();
  let view: HTMLElement | undefined;
  let observer: IntersectionObserver | undefined;
  onSettled(() => {
    if (isBlind || view === undefined) return;
    const seen = (entries: readonly IntersectionObserverEntry[]): void => {
      for (const { target, isIntersecting } of entries) {
        if (!isIntersecting) continue;
        observer?.unobserve(target);
        waiting.get(target)?.();
        waiting.delete(target);
      }
    };
    observer = new IntersectionObserver(seen, { root: view, rootMargin: '600px 0px' });
    for (const part of waiting.keys()) observer.observe(part);
    return () => observer?.disconnect();
  });
  /**
   * All of its text is on the page at once, to be searched and copied. The colours, an element for
   * each word, come as it is scrolled to: a large file has more of them than a page can take.
   */
  const show = (part: Part): JSX.Element => {
    const [isSeen, setIsSeen] = createSignal(isBlind);
    const numbers = part.lines.map((_, n) => part.from + n + 1).join('\n');
    return (
      <span
        class={styles.part}
        style={{ '--lines': `${part.lines.length}`, '--at': `${markIn(part) ?? 0}` }}
        data-n={numbers}
        data-marked={markIn(part) === undefined ? undefined : 'true'}
        ref={(element) => {
          if (isBlind) return;
          waiting.set(element, () => setIsSeen(true));
          observer?.observe(element);
        }}
      >
        <span class={styles.lines}>
          {isSeen()
            ? part.lines.map((line, n) => [
                n === 0 ? '' : '\n',
                line.map(([colour, words]) =>
                  colour === undefined ? words : <span class={styles[colour]}>{words}</span>,
                ),
              ])
            : part.lines.map(plain).join('\n')}
          {part.end}
        </span>
      </span>
    );
  };
  return (
    // A key scrolls what has the focus.
    <section
      ref={(element) => {
        view = element;
        props.ref(element);
      }}
      class={styles.code}
      style={{
        '--digits': `${String(lines().length).length}`,
        '--widest': `${widest(props.text)}`,
      }}
      tabindex="0"
      aria-label={props.label}
      onScroll={(event) => props.onScroll?.(event)}
    >
      <pre class={styles.all}>
        <For each={partsOf(lines())}>{show}</For>
      </pre>
    </section>
  );
}
