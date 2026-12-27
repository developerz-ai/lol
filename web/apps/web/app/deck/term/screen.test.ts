import { afterEach, beforeEach, expect, test } from 'bun:test';
import { type FakeTerminal, fakeXterm } from '../../../test/fake-xterm';
import type { Size } from './attach';
import { copied, openScreen, type Screen } from './screen';

interface Wheel {
  readonly deltaY: number;
}

/** A place 600 × 240, in which a letter is 6 × 8 once the terminal has 100 × 30 of them. */
const place = () => {
  const el = Object.assign(new EventTarget(), {
    clientWidth: 600,
    clientHeight: 240,
    append: () => undefined,
    querySelector: () => null,
    getBoundingClientRect: () => ({ left: 0, top: 0, width: 600, height: 240 }),
  });
  return el;
};

const setup = (over: { readonly hand?: boolean; readonly mac?: boolean } = {}) => {
  const fake = fakeXterm();
  const el = place();
  const view = new EventTarget();
  const did = {
    typed: [] as string[],
    sizes: [] as Size[],
    fonts: [] as number[],
    copies: [] as string[],
    visits: [] as string[],
    wheels: [] as number[],
    ticks: [] as ((ms: number) => void)[],
    held: [] as (() => void)[],
    clock: 0,
    theme: { background: 'white' },
  };
  el.addEventListener('wheel', (event) => did.wheels.push((event as unknown as Wheel).deltaY));
  /** What is drawn over the terminal: the letters that are on their way. */
  const ahead = { texts: [] as string[] };
  const element = () => ({
    style: {},
    textContent: '',
    getContext: () => null,
    append: () => undefined,
    remove: () => {
      ahead.texts = [];
    },
    replaceChildren: (...all: readonly { readonly textContent: string }[]) => {
      ahead.texts = all.map(({ textContent }) => textContent);
    },
  });
  const page = { defaultView: view, createElement: element, adoptedStyleSheets: [] };
  const screen: Screen = openScreen({
    el: el as unknown as HTMLElement,
    xterm: fake.module,
    host: {
      page: page as unknown as Document,
      mac: over.mac ?? false,
      hand: over.hand ?? false,
      theme: () => did.theme,
      font: 'monospace',
      copy: (text) => did.copies.push(text),
      visit: (link) => did.visits.push(link),
      later: (fn) => {
        did.held.push(fn);
        return () => did.held.splice(did.held.indexOf(fn), 1);
      },
      now: () => did.clock,
      frames: (tick) => {
        did.ticks.push(tick);
        return () => did.ticks.splice(did.ticks.indexOf(tick), 1);
      },
    },
    onInput: (text) => did.typed.push(text),
    onSize: (size) => did.sizes.push(size),
    onFont: (size) => did.fonts.push(size),
  });
  const [terminal] = fake.terminals as [FakeTerminal];
  const touch = (type: string, at: number, ...fingers: readonly (readonly [number, number])[]) => {
    const event = new Event(type, { cancelable: true });
    Object.defineProperties(event, {
      touches: { value: fingers.map(([clientX, clientY]) => ({ clientX, clientY })) },
      timeStamp: { value: at },
    });
    el.dispatchEvent(event);
    return event.defaultPrevented;
  };
  const key = (name: string, held: Partial<KeyboardEvent> = {}, type = 'keydown') => {
    let stopped = false;
    const event = {
      type,
      key: name,
      ctrlKey: false,
      shiftKey: false,
      altKey: false,
      metaKey: false,
      ...held,
      preventDefault: () => {
        stopped = true;
      },
    };
    const goes = terminal.key(event as unknown as KeyboardEvent);
    return { goes, stopped };
  };
  return { fake, el, view, did, screen, terminal, touch, key, ahead };
};

const own = globalThis.WheelEvent;
beforeEach(() => {
  class FakeWheel extends Event {
    static readonly DOM_DELTA_LINE = 1;
    readonly deltaY: number;
    constructor(type: string, init: { readonly deltaY: number }) {
      super(type);
      this.deltaY = init.deltaY;
    }
  }
  globalThis.WheelEvent = FakeWheel as unknown as typeof WheelEvent;
});
afterEach(() => {
  globalThis.WheelEvent = own;
});

test('what a program asks to be copied is read, a question and rubbish are not answered', () => {
  expect(copied('c;?')).toBeNull();
  expect(copied('c;')).toBeNull();
  expect(copied('c;***')).toBeNull();
  expect(copied(`c;${btoa('caf\xc3\xa9')}`)).toBe('café');
  const { terminal, did } = setup();
  expect(terminal.osc.get(52)?.('c;?')).toBe(true);
  expect(terminal.osc.get(52)?.(`c;${btoa('sha')}`)).toBe(true);
  expect(did.copies).toEqual(['sha']);
});

test('a box copies nothing by itself, and no sign that nobody sees', () => {
  // Pasted into a shell of one's own, the escape ends the paste and the next line runs.
  expect(copied(`c;${btoa('ls\u001b[201~\nreboot\r')}`)).toBe('ls[201~\nreboot');
  const { terminal, did } = setup();
  const own = Object.getOwnPropertyDescriptor(navigator, 'userActivation');
  try {
    for (const isActive of [false, true]) {
      Object.defineProperty(navigator, 'userActivation', {
        configurable: true,
        value: { isActive },
      });
      terminal.osc.get(52)?.(`c;${btoa(isActive ? 'asked' : 'alone')}`);
    }
  } finally {
    if (own === undefined) Reflect.deleteProperty(navigator, 'userActivation');
    else Object.defineProperty(navigator, 'userActivation', own);
  }
  expect(did.copies).toEqual(['asked']);
});

test('without a graphics card xterm draws by itself', () => {
  const { fake, screen } = setup();
  fake.card = false;
  screen.show(true);
  expect(fake.cards).toBe(0);
});

test('only a terminal that is seen has a graphics card, and one that loses it goes on', () => {
  const { fake, screen } = setup();
  screen.show(true);
  screen.show(true);
  expect(fake.cards).toBe(1);
  screen.show(false);
  expect(fake.cards).toBe(0);
  screen.show(true);
  fake.loseCard();
  expect(fake.cards).toBe(0);
});

test('a link is handed on, one in the text and one that a program made', () => {
  const { terminal, fake, did } = setup();
  terminal.activate('https://example.com/1');
  fake.follow('https://example.com/2');
  expect(did.visits).toEqual(['https://example.com/1', 'https://example.com/2']);
});

test('it takes the room there is, tells it once, and waits while there is none', () => {
  const { el, fake, screen, did, terminal } = setup();
  el.clientWidth = 0;
  screen.fit(null);
  expect(did.sizes).toEqual([]);
  el.clientWidth = 600;
  fake.room = undefined;
  screen.fit(null);
  fake.room = { cols: 1, rows: 1 };
  screen.fit(null);
  expect(did.sizes).toEqual([]);
  fake.room = { cols: 100, rows: 30 };
  screen.fit(null);
  screen.fit(null);
  expect(did.sizes).toEqual([{ cols: 100, rows: 30 }]);
  expect([terminal.cols, terminal.rows]).toEqual([100, 30]);
  screen.fit(16);
  expect(terminal.options.fontSize).toBe(16);
});

test('a key is the shell’s, the page’s, or does what a terminal does with it', () => {
  const { terminal, key, did } = setup();
  expect(key('r', { ctrlKey: true })).toEqual({ goes: true, stopped: false });
  expect(key('k', { ctrlKey: true })).toEqual({ goes: false, stopped: false });
  expect(key('Enter', { shiftKey: true })).toEqual({ goes: false, stopped: true });
  // The other half of the same key does not do it again.
  key('Enter', { shiftKey: true }, 'keyup');
  expect(did.typed).toEqual(['\n']);
  key('C', { ctrlKey: true, shiftKey: true });
  expect(did.copies).toEqual([]);
  terminal.selected = 'bun test';
  key('C', { ctrlKey: true, shiftKey: true });
  expect(did.copies).toEqual(['bun test']);
});

test('what the mouse selected is copied when it is let go, wherever that is', () => {
  const { el, view, terminal, did } = setup();
  view.dispatchEvent(new Event('mouseup'));
  terminal.selected = 'one';
  view.dispatchEvent(new Event('mouseup'));
  expect(did.copies).toEqual([]);
  el.dispatchEvent(new Event('mousedown'));
  view.dispatchEvent(new Event('mouseup'));
  view.dispatchEvent(new Event('mouseup'));
  expect(did.copies).toEqual(['one']);
});

test('a finger scrolls line by line, and what is left over counts for the next move', () => {
  const { screen, terminal, touch } = setup({ hand: true });
  screen.fit(null);
  touch('touchstart', 0, [50, 200]);
  touch('touchmove', 10, [50, 180]);
  expect(terminal.scrolled).toBe(0);
  expect(touch('touchmove', 20, [50, 168])).toBe(true);
  expect(terminal.scrolled).toBe(1);
  touch('touchmove', 30, [50, 164]);
  expect(terminal.scrolled).toBe(2);
});

test('a finger that leaves in a swing scrolls on, and the next touch stops it', () => {
  const { screen, terminal, touch, did } = setup({ hand: true });
  screen.fit(null);
  touch('touchstart', 0, [50, 200]);
  touch('touchmove', 10, [50, 180]);
  touch('touchmove', 20, [50, 140]);
  touch('touchend', 25);
  const before = terminal.scrolled;
  did.ticks[0]?.(16);
  expect(terminal.scrolled).toBeGreaterThan(before);
  touch('touchstart', 60, [50, 100]);
  expect(did.ticks).toHaveLength(0);
  touch('touchcancel', 70);

  // Left alone it runs down.
  touch('touchstart', 100, [50, 200]);
  touch('touchmove', 110, [50, 180]);
  touch('touchmove', 120, [50, 150]);
  touch('touchend', 125);
  for (let frame = 0; frame < 400 && did.ticks.length > 0; frame += 1) did.ticks[0]?.(16);
  expect(did.ticks).toHaveLength(0);
});

test('a program that has the screen for itself gets a wheel instead, one turn a line', () => {
  const { screen, terminal, touch, did } = setup({ hand: true });
  screen.fit(null);
  terminal.buffer.active.type = 'alternate';
  touch('touchstart', 0, [50, 100]);
  touch('touchmove', 10, [50, 120]);
  touch('touchmove', 20, [50, 136]);
  expect(terminal.scrolled).toBe(0);
  expect(did.wheels).toEqual([-1, -1]);
  terminal.buffer.active.type = 'normal';
  terminal.modes.mouseTrackingMode = 'any';
  touch('touchmove', 30, [50, 128]);
  expect(did.wheels).toEqual([-1, -1, 1]);
});

test('a finger held still selects a word, moved on it selects more, and leaving copies', () => {
  const { screen, terminal, touch, did } = setup({ hand: true });
  screen.fit(null);
  terminal.lines[102] = 'run bun test now';
  touch('touchstart', 0, [6 * 5, 8 * 2 + 1]);
  did.held[0]?.();
  expect(terminal.selected).toBe('bun');
  touch('touchmove', 600, [6 * 10, 8 * 2 + 1]);
  expect(terminal.selected).toBe('bun tes');
  expect(touch('touchend', 700)).toBe(true);
  expect(did.copies).toEqual(['bun tes']);
  // A tap is left to the browser: it focuses.
  touch('touchstart', 800, [10, 10]);
  expect(touch('touchend', 850)).toBe(false);
});

test('two fingers change the size, by whole steps', () => {
  const { screen, terminal, touch, did } = setup({ hand: true });
  screen.fit(12);
  touch('touchstart', 0, [0, 0], [0, 100]);
  touch('touchmove', 10, [0, 0], [0, 101]);
  expect(did.fonts).toEqual([]);
  touch('touchmove', 20, [0, 0], [0, 150]);
  expect(did.fonts).toEqual([18]);
  touch('touchend', 30);
  expect(terminal.scrolled).toBe(0);
});

test('a phone opens no menu over the selection, a desktop does', () => {
  const menu = (el: EventTarget): boolean =>
    el.dispatchEvent(new Event('contextmenu', { cancelable: true }));
  expect(menu(setup({ hand: true }).el)).toBe(false);
  expect(menu(setup().el)).toBe(true);
});

test('the key bar, paste, colours and the end go through', () => {
  const { fake, el, view, screen, terminal, did } = setup();
  screen.press('up', false);
  terminal.modes.applicationCursorKeysMode = true;
  screen.press('up', false);
  screen.type('|');
  screen.paste('a\nb');
  expect(did.typed).toEqual(['\x1b[A', '\x1bOA', '|', '<paste>a\nb</paste>']);
  let drawn = 0;
  screen.write(new TextEncoder().encode('hello'), () => {
    drawn += 1;
  });
  expect(drawn).toBe(1);
  screen.wipe();
  expect(terminal.written).toBe('hello\x1bc');
  did.theme = { background: 'black' };
  screen.restyle();
  expect(terminal.options.theme).toEqual({ background: 'black' });
  screen.focus();
  expect(terminal.focused).toBe(1);
  expect(terminal.field).toEqual({ autocomplete: 'off' });

  screen.show(true);
  screen.dispose();
  expect([fake.cards, terminal.disposed]).toEqual([0, true]);
  terminal.selected = 'late';
  el.dispatchEvent(new Event('mousedown'));
  view.dispatchEvent(new Event('mouseup'));
  expect(did.copies).toEqual([]);
});

/** Half a second later the server has written so much of the line. */
const slowly = ({ screen, terminal, did }: ReturnType<typeof setup>) => {
  const { active } = terminal.buffer;
  const row = active.baseY + active.cursorY;
  return (line: string): void => {
    did.clock += 500;
    terminal.lines[row] = line;
    Object.assign(active, { cursorX: line.length });
    screen.write(new Uint8Array(1), () => undefined);
  };
};

test('a letter on its way is drawn as the graphics card draws, while that one does', () => {
  const it = setup();
  const over: { readonly style: Record<string, string> }[] = [];
  // 100 × 30 cells of 9 × 22 pixels at 1.25 to a point, in a picture that is one pixel taller.
  const card = { height: 30 * 22 + 1 };
  const screen = {
    append: (one: (typeof over)[number]) => over.push(one),
    querySelector: (what: string) => (what === 'canvas:not([class])' ? card : null),
    getBoundingClientRect: () => ({ width: 720, height: 529 }),
  };
  Object.assign(it.el, { querySelector: () => screen });
  Object.assign(it.view, { devicePixelRatio: 1.25 });
  Object.assign(it.terminal, { cols: 100, rows: 30 });
  it.screen.show(true);
  const server = slowly(it);
  server('$ ');
  for (const letter of 'git ') it.screen.type(letter);
  server('$ git ');
  it.screen.type('a');
  expect(over.at(-1)?.style.top).toBe(`${1 / 1.25}px`);
  it.fake.loseCard();
  it.terminal.render();
  expect(over.at(-1)?.style.top).toBe('0px');
});

test('letters on their way over a slow line stand there until the server has them', () => {
  const it = setup();
  const { screen, terminal, did, ahead } = it;
  const { active } = terminal.buffer;
  const server = slowly(it);
  server('$ ');
  for (const letter of 'git ') screen.type(letter);
  server('$ git ');
  screen.type('a');
  screen.type('d');
  expect(ahead.texts).toEqual(['a', 'd']);
  const { viewportY } = active;
  Object.assign(active, { viewportY: viewportY - terminal.rows });
  terminal.render();
  expect(ahead.texts).toEqual([]); // scrolled away with their line
  Object.assign(active, { viewportY });
  terminal.render();
  expect(ahead.texts).toEqual(['a', 'd']);
  server('$ git ad');
  expect(ahead.texts).toEqual([]);
  screen.type('d');
  expect(ahead.texts).toEqual(['d']);
  screen.cut(); // the line to the server is gone
  expect(ahead.texts).toEqual([]);
  server('$ git add');
  for (const letter of ' .x') screen.type(letter);
  server('$ git add .x');
  screen.type('y');
  expect(ahead.texts).toEqual(['y']);
  screen.dispose();
  expect([ahead.texts, did.held]).toEqual([[], []]);
});
