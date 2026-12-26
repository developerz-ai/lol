// Draws the letters that are on their way (`guess.ts`) over the terminal, from its cursor on. They
// are never written into it: when one was wrong there is nothing to take back.
import type { Terminal } from '@xterm/xterm';
import { guessing } from './guess';

export interface Ahead {
  typed(text: string): void;
  drawn(): void;
  /** The picture is another one, of the same words. */
  moved(): void;
  /** Another size, another screen, no connection: what was on its way is no more. */
  forget(): void;
}

const LOOK_MS = 1000;

export const lettersAhead = (
  terminal: Terminal,
  page: Pick<Document, 'createElement'>,
  /** Where xterm draws. */
  screen: () => HTMLElement,
  now: () => number,
  later: (fn: () => void, ms: number) => () => void,
): Ahead => {
  const guess = guessing(() => {
    const { baseY, cursorX, cursorY, getLine } = terminal.buffer.active;
    const row = baseY + cursorY;
    const line = getLine.call(terminal.buffer.active, row);
    return { row, before: line?.translateToString(false, 0, cursorX) ?? '' };
  }, now);
  let over: HTMLElement | undefined;
  let stop = (): void => undefined;

  const draw = (): void => {
    const { baseY, cursorX, cursorY, viewportY } = terminal.buffer.active;
    const text = guess.ahead();
    stop();
    const row = baseY + cursorY - viewportY;
    // The last cell is left alone, there each program wraps in its own way.
    if (text === '' || row >= terminal.rows || cursorX + text.length >= terminal.cols) {
      over?.remove();
      over = undefined;
      return;
    }
    // Also when the server says nothing more: what never comes back is not left standing.
    stop = later(draw, LOOK_MS);
    const at = screen();
    const box = at.getBoundingClientRect();
    const [width, height] = [box.width / terminal.cols, box.height / terminal.rows];
    if (over === undefined) {
      over = page.createElement('div');
      over.ariaHidden = 'true';
      at.append(over);
    }
    const { theme, fontFamily, fontSize } = terminal.options;
    Object.assign(over.style, {
      position: 'absolute',
      zIndex: '5',
      pointerEvents: 'none',
      display: 'grid',
      gridAutoFlow: 'column',
      gridAutoColumns: `${width}px`,
      left: `${cursorX * width}px`,
      top: `${row * height}px`,
      height: `${height}px`,
      font: `${fontSize}px/${height}px ${fontFamily}`,
      whiteSpace: 'pre',
      color: theme?.foreground ?? '',
      background: theme?.background ?? '',
      // The cursor, which stays where the server knows it, is under the first of them.
      borderInlineEnd: `2px solid ${theme?.cursor ?? 'currentColor'}`,
    });
    over.replaceChildren(
      ...[...text].map((letter) => {
        const cell = page.createElement('span');
        cell.textContent = letter;
        return cell;
      }),
    );
  };

  /** vim, less and a tmux of one's own answer a key with whatever they like. */
  const own = (): boolean => terminal.buffer.active.type === 'normal';
  return {
    typed(text) {
      if (own()) guess.typed(text);
      else guess.forget();
      draw();
    },
    drawn() {
      if (own()) guess.drawn();
      else guess.forget();
      draw();
    },
    moved: draw,
    forget() {
      guess.forget();
      draw();
    },
  };
};
