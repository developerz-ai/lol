// A line of code in its colours, wherever one is shown: in the file, among the changes.

import type { JSX } from '@solidjs/web';
import styles from './code.module.scss';
import type { PaintedLine } from './paint';

/** A word without a colour is no element: a large file has more of them than a page can take. */
export const piecesOf = (line: PaintedLine): JSX.Element =>
  line.map(([colour, words]) =>
    colour === undefined ? words : <span class={styles[colour]}>{words}</span>,
  );

/** The same without its colours. */
export const wordsOf = (line: PaintedLine): string => line.map(([, words]) => words).join('');
