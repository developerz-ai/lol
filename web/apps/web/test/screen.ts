// A terminal's screen for tests: xterm without one, and a host that writes down what it is told.
import { afterEach, beforeEach } from 'bun:test';
import type { Size } from '../app/deck/term/attach';
import { openScreen, type Screen } from '../app/deck/term/screen';
import { type FakeTerminal, fakeXterm } from './fake-xterm';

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

/** A screen over an xterm without one, and all that it did. */
export const setup = (over: { readonly hand?: boolean; readonly mac?: boolean } = {}) => {
  const fake = fakeXterm();
  const el = place();
  const view = new EventTarget();
  const did = {
    typed: [] as string[],
    sizes: [] as Size[],
    fonts: [] as number[],
    copies: [] as string[],
    visits: [] as string[],
    opened: [] as (readonly [string, number | undefined])[],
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
      paths: {
        dirs: () => ['/w'],
        find: async (_dirs, paths) =>
          paths.map((path) => ({ path: `/w/${path}`, kind: 'file', root: '/w' }) as const),
        open: ({ path }, line) => did.opened.push([path, line]),
      },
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

const own = { wheel: globalThis.WheelEvent, mouse: globalThis.MouseEvent };
/** The events that a screen makes itself; `bun test` has none of them. */
export const withEvents = (): void => {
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
    // Made for xterm alone, which is not here.
    globalThis.MouseEvent = Event as unknown as typeof MouseEvent;
  });
  afterEach(() => {
    globalThis.WheelEvent = own.wheel;
    globalThis.MouseEvent = own.mouse;
  });
};
