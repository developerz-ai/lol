// The text of a file to read: its lines with their numbers, in colours.

import type { JSX } from '@solidjs/web';
import { createMemo, For } from 'solid-js';
import styles from './files.module.scss';
import type { LanguageName } from './languages';
import { type PaintedLine, paint } from './paint';

/** Lines the browser leaves out together while they are not in sight. */
const PART = 80;

interface Part {
  /** The number of the line before it. */
  readonly from: number;
  readonly lines: readonly PaintedLine[];
  readonly isLast: boolean;
}

const partsOf = (lines: readonly PaintedLine[]): readonly Part[] =>
  Array.from({ length: Math.ceil(lines.length / PART) }, (_, n) => ({
    from: n * PART,
    lines: lines.slice(n * PART, (n + 1) * PART),
    isLast: (n + 1) * PART >= lines.length,
  }));

export function Code(props: {
  readonly text: string;
  readonly language: LanguageName | undefined;
  readonly ref: (element: HTMLElement) => void;
}): JSX.Element {
  const lines = createMemo(() => paint(props.text, props.language));
  return (
    // A key scrolls what has the focus.
    <pre
      ref={props.ref}
      class={styles.code}
      style={{ '--digits': `${String(lines().length).length}` }}
      tabindex="0"
    >
      <For each={partsOf(lines())}>
        {(part) => (
          <span class={styles.part} style={{ '--lines': `${part.lines.length}` }}>
            {part.lines.map((line, n) => (
              <>
                <span class={styles.line} data-n={part.from + n + 1}>
                  {line.map(([colour, words]) =>
                    colour === undefined ? words : <span class={styles[colour]}>{words}</span>,
                  )}
                </span>
                {part.isLast && n === part.lines.length - 1 ? '' : '\n'}
              </>
            ))}
          </span>
        )}
      </For>
    </pre>
  );
}
