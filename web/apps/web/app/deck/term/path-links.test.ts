import { afterEach, beforeEach, expect, test } from 'bun:test';
import type { FoundPath } from '@web/protocol';
import type { ILink, ILinkProvider, Terminal } from '@xterm/xterm';
import { stopwatch } from '../../../test/stopwatch';
import { lineAt, pathLinks } from './path-links';
import { MOST_LETTERS, pathsIn } from './paths';
import type { Cell } from './select';

const COLS = 20;

/** The rows of a terminal as xterm keeps them; one that begins with `>` goes on from the one above. */
const terminalOf = (rows: readonly (string | readonly string[])[]) => {
  const lines = rows.map((row) => {
    const isWrapped = row[0] === '>';
    const letters = typeof row === 'string' ? (row.match(/.\p{M}*/gsu) ?? []) : row;
    // A letter of two cells is one with its width, and one after it with none.
    const cells = letters.slice(isWrapped ? 1 : 0).flatMap((letter) =>
      letter.charCodeAt(0) > 0x2e80
        ? [
            { letter, width: 2 },
            { letter: '', width: 0 },
          ]
        : [{ letter, width: 1 }],
    );
    return { isWrapped, cells };
  });
  let cell = { letter: '', width: 1 };
  const read = { getChars: () => cell.letter, getWidth: () => cell.width };
  const providers: ILinkProvider[] = [];
  const terminal = {
    ...{ cols: COLS, rows: 4 },
    modes: { mouseTrackingMode: 'none' },
    buffer: {
      active: {
        getNullCell: () => read,
        getLine: (y: number) => {
          const line = lines[y];
          return (
            line && {
              isWrapped: line.isWrapped,
              getCell: (x: number) => {
                cell = line.cells[x] ?? { letter: '', width: 1 };
                return read;
              },
            }
          );
        },
      },
    },
    registerLinkProvider: (one: ILinkProvider) => {
      providers.push(one);
      return { dispose: () => void providers.splice(providers.indexOf(one), 1) };
    },
  };
  return { terminal: terminal as unknown as Terminal, providers };
};

const file = (path: string): FoundPath => ({ path, kind: 'file', root: '/w' });

const setup = (
  rows: readonly string[],
  over: {
    readonly there?: readonly string[];
    readonly hand?: boolean;
    readonly answer?: () => Promise<never>;
    /** It answers when `did.answers` is called. */
    readonly held?: boolean;
  } = {},
) => {
  const { terminal, providers } = terminalOf(rows);
  const did = {
    asked: [] as (readonly string[])[],
    opened: [] as (readonly [string, number | undefined])[],
    waiting: [] as (() => void)[],
    held: [] as (() => void)[],
    answers: async () => {
      for (const answer of did.held.splice(0)) answer();
      await Bun.sleep(0);
    },
    clock: 0,
    dirs: ['/w'] as readonly string[],
    there: new Set(over.there ?? []),
  };
  /** 240 high with four rows: each is 60. */
  const drawn = Object.assign(new EventTarget(), {
    getBoundingClientRect: () => ({ top: 0, height: 240 }),
  });
  /** What xterm does with a pointer: it asks once for each line that it comes to. */
  const shown = { row: -1, links: [] as readonly ILink[] };
  drawn.addEventListener('mousemove', (event) => {
    const row = Math.floor((event as MouseEvent).clientY / 60);
    if (row === shown.row) return;
    shown.row = row;
    shown.links = [];
    for (const { provideLinks } of providers) {
      let isSync = true;
      provideLinks(row + 1, (links) => {
        // Later than this no link of any kind would be shown until then.
        expect(isSync).toBe(true);
        shown.links = links ?? [];
      });
      isSync = false;
    }
  });
  const move = (row: number): void => {
    drawn.dispatchEvent(new MouseEvent('mousemove', { clientX: 5, clientY: row * 60 + 30 }));
  };
  const links = pathLinks({
    terminal,
    drawnIn: () => drawn as unknown as HTMLElement,
    pointer: over.hand === true ? undefined : { x: 5, y: 30 },
    host: {
      dirs: () => did.dirs,
      find: async (_dirs, paths) => {
        did.asked.push(paths);
        if (over.answer !== undefined) return await over.answer();
        if (over.held === true) await new Promise<void>((answer) => did.held.push(answer));
        return paths.map((path) => (did.there.has(path) ? file(`/w/${path}`) : null));
      },
      open: ({ path }, line) => did.opened.push([path, line]),
    },
    later: (fn) => {
      did.waiting.push(fn);
      return () => {
        did.waiting = did.waiting.filter((each) => each !== fn);
      };
    },
    now: () => did.clock,
  });
  /** The pointer has come to rest, and the server has answered. */
  const rest = async (): Promise<void> => {
    const due = did.waiting;
    did.waiting = [];
    for (const fn of due) fn();
    await Bun.sleep(0);
  };
  const under = (): readonly string[] => shown.links.map(({ text }) => text);
  /** Pressed, and opened as soon as that is known. */
  const press = async (cell: Cell): Promise<void> => (await links.press(cell))?.();
  return { did, drawn, terminal, links, press, move, rest, under, shown, providers };
};

const own = globalThis.MouseEvent;
beforeEach(() => {
  class FakeMouse extends Event {
    readonly clientX: number;
    readonly clientY: number;
    constructor(type: string, at: { readonly clientX: number; readonly clientY: number }) {
      super(type);
      this.clientX = at.clientX;
      this.clientY = at.clientY;
    }
  }
  globalThis.MouseEvent = FakeMouse as unknown as typeof MouseEvent;
});
afterEach(() => {
  globalThis.MouseEvent = own;
});

test('a line is put together from its rows, with the cells of each letter', () => {
  const { terminal } = terminalOf(['before', '错误 src/很长/refund', '>ed.ts:3', 'after']);
  const line = lineAt(terminal, 2);
  expect(line.text.trimEnd()).toBe('错误 src/很长/refunded.ts:3');
  expect(lineAt(terminal, 1)).toEqual(line);
  // Two cells each: the third letter is a blank in the fifth cell.
  expect([line.from.slice(0, 4), line.to.slice(0, 4)]).toEqual([
    [COLS, COLS + 2, COLS + 4, COLS + 5],
    [COLS + 1, COLS + 3, COLS + 4, COLS + 5],
  ]);
  expect(line.from[line.text.indexOf('ed.ts')]).toBe(2 * COLS);
});

test('a wide letter that had no room at the end of a row leaves no gap in the name', () => {
  const { terminal } = terminalOf(['src/aaaaaaaaaaaaaaa', '>错.ts']);
  expect(lineAt(terminal, 0).text.trimEnd()).toBe('src/aaaaaaaaaaaaaaa错.ts');
});

test('pointed at, what is there is a link and nothing else is; nobody is asked twice', async () => {
  const { did, move, rest, under, shown } = setup(['a.ts b.ts and/or', 'no path in here'], {
    there: ['a.ts'],
  });
  // The pointer was on the first row when this was loaded.
  expect([under(), did.asked]).toEqual([[], []]);
  await rest();
  expect(under()).toEqual(['a.ts']);
  expect(did.asked).toEqual([['a.ts', 'b.ts']]);
  expect(shown.links[0]?.range).toEqual({ start: { x: 1, y: 1 }, end: { x: 4, y: 1 } });
  // xterm's own click does nothing: a press is heard by `press`, or it would open twice.
  shown.links[0]?.activate({} as MouseEvent, 'a.ts');
  expect(did.opened).toEqual([]);
  move(1);
  await rest();
  expect(under()).toEqual([]);
  move(0);
  expect(under()).toEqual(['a.ts']);
  await rest();
  expect(did.asked).toHaveLength(1);
});

test('a pointer that only passes asks for nothing', async () => {
  const { did, move, rest } = setup(['a.ts', 'b.ts', 'c.ts']);
  move(1);
  move(2);
  await rest();
  expect(did.asked).toEqual([['c.ts']]);
});

test('a path over the end of a row is one link, from either row', async () => {
  const { did, move, rest, under, shown, press } = setup(
    ['at app/deck/files/tr', '>ee.tsx:42:7', 'x'],
    { there: ['app/deck/files/tree.tsx'] },
  );
  await rest();
  expect(under()).toEqual(['app/deck/files/tree.tsx:42:7']);
  expect(shown.links[0]?.range).toEqual({ start: { x: 4, y: 1 }, end: { x: 11, y: 2 } });
  move(1);
  expect(under()).toHaveLength(1);
  await press({ col: 2, row: 1 });
  expect(did.opened).toEqual([['/w/app/deck/files/tree.tsx', 42]]);
});

test('what was not there is asked for again soon, and what was there after a while', async () => {
  const { did, move, rest, under } = setup(['a.ts b.ts', ''], { there: ['a.ts'] });
  await rest();
  did.there.add('b.ts');
  const again = async (ms: number): Promise<void> => {
    did.clock += ms;
    move(1);
    move(0);
    await rest();
  };
  await again(1000);
  expect(under()).toEqual(['a.ts']);
  await again(5000);
  expect(under()).toEqual(['a.ts', 'b.ts']);
  expect(did.asked.at(-1)).toEqual(['b.ts']);
  await again(61_000);
  expect(did.asked.at(-1)).toEqual(['a.ts', 'b.ts']);
  // In another folder the same words are other files.
  did.dirs = ['/w/web'];
  await again(1);
  expect(did.asked).toHaveLength(4);
});

test('a press opens it, also before anybody has pointed at it', async () => {
  const { did, providers, press } = setup(['see a.ts:12 or b.ts'], { there: ['a.ts'], hand: true });
  expect(providers).toHaveLength(0);
  await press({ col: 6, row: 0 });
  expect(did.opened).toEqual([['/w/a.ts', 12]]);
  // Beside it, and on one that is not there.
  await press({ col: 1, row: 0 });
  await press({ col: 16, row: 0 });
  await press({ col: 3, row: 9 });
  expect(did.opened).toHaveLength(1);
  expect(did.asked).toEqual([['a.ts', 'b.ts']]);
});

test('of two presses only the last one opens, and none in a terminal that is gone', async () => {
  const { did, links, press } = setup(['a.ts b.ts'], { there: ['a.ts', 'b.ts'] });
  await Promise.all([press({ col: 0, row: 0 }), press({ col: 5, row: 0 })]);
  expect(did.opened).toEqual([['/w/b.ts', undefined]]);
  const late = press({ col: 0, row: 0 });
  links.dispose();
  await late;
  expect(did.opened).toHaveLength(1);
});

test('a relay that does not know the question leaves text, and is not asked all the time', async () => {
  const { did, move, rest, under, press } = setup(['a.ts', ''], {
    answer: () => Promise.reject(new Error('invalid')),
  });
  await rest();
  await press({ col: 0, row: 0 });
  move(1);
  move(0);
  await rest();
  expect([under(), did.opened, did.asked.length]).toEqual([[], [], 1]);
});

test('an answer for a pointer that has left waits until it is back', async () => {
  const { drawn, move, rest, under, shown } = setup(['a.ts'], { there: ['a.ts'] });
  drawn.dispatchEvent(new Event('mouseleave'));
  await rest();
  expect(under()).toEqual([]);
  move(0);
  expect(under()).toEqual(['a.ts']);
  expect(shown.row).toBe(0);
});

test('gone with its terminal', async () => {
  const { did, links, move, providers, rest } = setup(['a.ts', 'b.ts']);
  links.dispose();
  expect(providers).toHaveLength(0);
  move(1);
  await rest();
  expect(did.asked).toEqual([]);
});

test('letters that are piled up in a cell cost no time, and are no path', () => {
  const pile = `a${'\u0301'.repeat(60_000)}`;
  const { terminal } = terminalOf([[pile, ' ', ...'src/a.ts']]);
  const took = stopwatch();
  expect(pathsIn(lineAt(terminal, 0).text).map(({ path }) => path)).toEqual(['src/a.ts']);
  // Two marks on a letter are how some write.
  const some = terminalOf([[...'src/', 'e\u0301\u0323', ...'.ts']]);
  expect(pathsIn(lineAt(some.terminal, 0).text)[0]?.path).toBe('src/e\u0301\u0323.ts');
  const many = Array.from({ length: 100 }, () => `>${`e${'\u0301'.repeat(8)}`.repeat(COLS)}`);
  expect(lineAt(terminalOf(many).terminal, 50).text.length).toBeLessThanOrEqual(MOST_LETTERS);
  expect(took()).toBeLessThan(250);
});

test('a server that does not answer is asked one thing at a time, and then the latest', async () => {
  const rows = Array.from({ length: 70 }, (_, n) => `src/${n}.ts`);
  const { did, move, rest, press } = setup(rows, { there: ['src/3.ts', 'src/9.ts'], held: true });
  for (const [row] of rows.entries()) {
    move(row);
    await rest();
  }
  expect(did.asked).toEqual([['src/0.ts']]);
  // A press waits before all that is only pointed at.
  const pressed = press({ col: 1, row: 9 });
  move(3);
  await rest();
  expect(did.asked).toHaveLength(1);
  await did.answers();
  expect(did.asked).toEqual([['src/0.ts'], ['src/9.ts']]);
  await did.answers();
  await pressed;
  expect(did.opened).toEqual([['/w/src/9.ts', undefined]]);
  await did.answers();
  expect(did.asked.length).toBeLessThanOrEqual(3);
});

test('a program that has the mouse has all of it: nothing is asked and nothing is a link', async () => {
  const { did, terminal, move, rest, under } = setup(['a.ts', 'a.ts'], { there: ['a.ts'] });
  Object.assign(terminal.modes, { mouseTrackingMode: 'drag' });
  move(1);
  await rest();
  expect([did.asked, under()]).toEqual([[], []]);
});
