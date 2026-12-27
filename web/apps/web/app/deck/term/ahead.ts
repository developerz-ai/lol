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

/** What the graphics card draws the terminal into. */
export interface Card {
  /** Its pixels to a point. */
  readonly ratio: number;
  /** In pixels: at a ratio like 1.25 it can be one more or one less than the rows need. */
  readonly height: number;
}

const LOOK_MS = 1000;

/**
 * The letters as xterm draws them on the graphics card. It rounds their height in a way of its own,
 * up to two pixels from where CSS puts them, and each letter would hop when the real one comes. The
 * numbers are those of `WebglRenderer._updateDimensions` and `TextureAtlas`.
 */
const paint = (
  canvas: HTMLCanvasElement,
  text: string,
  cell: { readonly width: number; readonly height: number },
  { fontFamily, fontSize = 0, theme }: Terminal['options'],
  ratio: number,
): void => {
  const pen = canvas.getContext('2d', { alpha: false });
  if (pen === null) return;
  pen.font = `${fontSize}px ${fontFamily}`;
  const { fontBoundingBoxAscent, fontBoundingBoxDescent } = pen.measureText('W');
  const letter = Math.ceil((fontBoundingBoxAscent + fontBoundingBoxDescent) * ratio);
  Object.assign(canvas, { width: text.length * cell.width, height: cell.height });
  pen.fillStyle = theme?.background ?? '#000';
  pen.fillRect(0, 0, canvas.width, canvas.height);
  pen.fillStyle = theme?.foreground ?? '#fff';
  pen.font = `${fontSize * ratio}px ${fontFamily}`;
  pen.textBaseline = navigator.userAgent.includes('Firefox') ? 'bottom' : 'ideographic';
  const foot = Math.round((cell.height - letter) / 2) + letter;
  for (const [at, one] of [...text].entries()) pen.fillText(one, at * cell.width, foot);
};

export const lettersAhead = (
  terminal: Terminal,
  page: Pick<Document, 'createElement'>,
  /** Where xterm draws. */
  screen: () => HTMLElement,
  now: () => number,
  later: (fn: () => void, ms: number) => () => void,
  /** Null while the page draws the terminal. */
  card: () => Card | null,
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
    const drawing = card();
    const { ratio, height: tall } = drawing ?? { ratio: 1, height: box.height };
    // In pixels. There a cell has whole ones, and the last row stands on the lower edge, not the
    // first at the upper one.
    const whole = drawing === null ? (size: number) => size : Math.round;
    const width = whole((box.width * ratio) / terminal.cols);
    const height = whole((box.height * ratio) / terminal.rows);
    const lower = tall - terminal.rows * height;
    const points = (pixels: number): string => `${pixels / ratio}px`;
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
      gridAutoColumns: points(width),
      left: points(cursorX * width),
      top: points(row * height + lower),
      height: points(height),
      font: `${fontSize}px/${points(height)} ${fontFamily}`,
      whiteSpace: 'pre',
      color: theme?.foreground ?? '',
      background: theme?.background ?? '',
      // The cursor, which stays where the server knows it, is under the first of them.
      borderInlineEnd: `2px solid ${theme?.cursor ?? 'currentColor'}`,
    });
    if (drawing !== null) {
      const canvas = page.createElement('canvas');
      paint(canvas, text, { width, height }, terminal.options, ratio);
      Object.assign(canvas.style, { width: points(text.length * width), height: points(height) });
      over.replaceChildren(canvas);
      return;
    }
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
