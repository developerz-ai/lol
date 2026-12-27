import { expect, test } from 'bun:test';
import type { Terminal } from '@xterm/xterm';
import { FakeTerminal } from '../../../test/fake-xterm';
import { type Card, lettersAhead } from './ahead';

/** What of an element this draws with. */
class Drawn {
  readonly style: Record<string, string> = {};
  children: Drawn[] = [];
  textContent = '';
  parent: Drawn | undefined;
  append(child: Drawn): void {
    child.parent = this;
    this.children.push(child);
  }
  replaceChildren(...all: Drawn[]): void {
    this.children = all;
  }
  remove(): void {
    if (this.parent !== undefined) this.parent.children = [];
  }
  box = { width: 800, height: 480 };
  getBoundingClientRect() {
    return this.box;
  }
  /** Each letter as it was drawn on a canvas, with its place in it. */
  readonly letters: [text: string, x: number, y: number][] = [];
  getContext() {
    const measureText = () => ({ fontBoundingBoxAscent: 11, fontBoundingBoxDescent: 4 });
    const fillText = (...at: [string, number, number]) => this.letters.push(at);
    return { measureText, fillRect: () => undefined, fillText };
  }
}

/** 80 × 24 cells of 10 × 20, the prompt in the third row, and four letters typed and echoed. */
const setup = (card: Card | null = null, box = { width: 800, height: 480 }) => {
  const theme = { foreground: 'black', background: 'white', cursor: 'red' };
  const terminal = new FakeTerminal({ fontFamily: 'mono', fontSize: 14, theme });
  const screen = new Drawn();
  screen.box = box;
  const { active } = terminal.buffer;
  let clock = 0;
  const held: (() => void)[] = [];
  const ahead = lettersAhead(
    terminal as unknown as Terminal,
    { createElement: () => new Drawn() } as never,
    () => screen as never,
    () => clock,
    (fn) => {
      held.push(fn);
      return () => void held.splice(held.indexOf(fn), 1);
    },
    () => card,
  );
  /** Half a second later the server has written so much. */
  const shows = (line: string): void => {
    clock += 500;
    terminal.lines[102] = line;
    Object.assign(active, { cursorX: line.length, cursorY: 2 });
    ahead.drawn();
  };
  const type = (text: string): void => {
    for (const letter of text) ahead.typed(letter);
  };
  shows('$ ');
  type('git ');
  shows('$ git ');
  return {
    active,
    ahead,
    shows,
    type,
    held,
    /** The server says nothing more. */
    pass: (seconds: number): void => {
      for (let second = 0; second < seconds; second += 1) {
        clock += 1000;
        for (const each of held.splice(0)) each();
      }
    },
    over: () => screen.children[0],
    text: () => screen.children[0]?.children.map((cell) => cell.textContent).join('') ?? null,
  };
};

test('stands at the cursor, one letter a cell, and is gone when the letters are there', () => {
  const it = setup();
  expect(it.over()).toBeUndefined();
  it.type('add');
  expect(it.text()).toBe('add');
  expect(it.over()?.style).toMatchObject({
    left: '60px',
    top: '40px',
    width: '30px',
    height: '20px',
    gridAutoColumns: '10px',
    background: 'white',
  });
  it.shows('$ git ad');
  expect(it.text()).toBe('d');
  expect(it.over()?.style.left).toBe('80px');
  it.shows('$ git add');
  expect(it.over()).toBeUndefined();
});

test('nothing over vim, at the end of a row, where one scrolled away, or without a line', () => {
  const vim = setup();
  vim.type('a');
  Object.assign(vim.active, { type: 'alternate' });
  vim.type('b');
  expect(vim.text()).toBeNull();
  vim.shows('~');
  expect(vim.text()).toBeNull();

  const wide = setup();
  wide.type('x'.repeat(73));
  expect(wide.text()).toHaveLength(73);
  wide.type('x');
  expect(wide.text()).toBeNull();

  const up = setup();
  Object.assign(up.active, { viewportY: 60 });
  up.type('a');
  expect(up.text()).toBeNull();

  const cut = setup();
  cut.type('a');
  expect(cut.text()).toBe('a');
  cut.ahead.forget();
  expect(cut.text()).toBeNull();
});

test('a key that a program does nothing with is not left standing, and nothing runs on after it', () => {
  const it = setup();
  it.type('q');
  it.pass(2);
  expect(it.text()).toBe('q');
  it.pass(3);
  expect([it.text(), it.held.length]).toEqual([null, 0]);
  it.type('a');
  expect(it.text()).toBeNull(); // until the program echoes again
});

// Failure first: CSS put each letter up to two pixels from where the graphics card drew the real one
// a moment later, so what was typed hopped, key after key. The numbers are a real xterm's, 24 rows
// of 80 at 13 points; `bun apps/web/dev/letters-in-place.ts` measures it in a browser.
test('over the graphics card a letter has the pixels the real one will have', () => {
  // 1.25 pixels to a point: letters 19 high in cells of 9 × 22, and a picture one pixel too tall.
  const card = { ratio: 1.25, height: 24 * 22 + 1 };
  const it = setup(card, { width: 576, height: 423 });
  it.type('ad');
  const { style, children } = it.over() ?? new Drawn();
  expect(style.left).toBe(`${(6 * 9) / 1.25}px`);
  expect(style.top).toBe(`${(2 * 22 + 1) / 1.25}px`);
  // The canvas takes no room of its own: without this the cursor stood before the letters.
  expect([style.width, style.height]).toEqual([`${18 / 1.25}px`, `${22 / 1.25}px`]);
  const [canvas] = children;
  expect(canvas).toMatchObject({ width: 2 * 9, height: 22 });
  expect(canvas?.letters).toEqual([
    ['a', 0, 2 + 19],
    ['d', 9, 2 + 19],
  ]);
});

test('letters are drawn again when they or their place change, and not with each picture', () => {
  const it = setup({ ratio: 1, height: 480 });
  it.type('ad');
  const [canvas] = it.over()?.children ?? [];
  it.ahead.moved();
  expect(it.over()?.children[0]).toBe(canvas as Drawn);
  it.type('d');
  expect(it.over()?.children[0]).not.toBe(canvas as Drawn);
});

test('a letter that is gone and typed again in the same place shows again', () => {
  const it = setup({ ratio: 1, height: 480 });
  it.type('a');
  it.ahead.forget();
  expect(it.over()).toBeUndefined();
  it.shows('$ ');
  it.type('git ');
  it.shows('$ git ');
  it.type('a');
  expect(it.over()?.children[0]?.letters).toHaveLength(1);
});
