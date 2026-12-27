import { expect, test } from 'bun:test';
import type { Terminal } from '@xterm/xterm';
import { FakeTerminal } from '../../../test/fake-xterm';
import { lettersAhead } from './ahead';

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
  getBoundingClientRect() {
    return { width: 800, height: 480 };
  }
}

/** 80 × 24 cells of 10 × 20, the prompt in the third row, and four letters typed and echoed. */
const setup = () => {
  const theme = { foreground: 'black', background: 'white', cursor: 'red' };
  const terminal = new FakeTerminal({ fontFamily: 'mono', fontSize: 14, theme });
  const screen = new Drawn();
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
    height: '20px',
    gridAutoColumns: '10px',
    pointerEvents: 'none',
    background: 'white',
  });
  it.shows('$ git ad');
  expect(it.text()).toBe('d');
  expect(it.over()?.style['left']).toBe('80px');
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
