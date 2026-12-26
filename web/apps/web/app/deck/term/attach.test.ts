import { expect, test } from 'bun:test';
import type { Problem } from '@web/protocol';
import type { TermSink } from '../store/types';
import { type AttachState, attach } from './attach';

const encoder = new TextEncoder();
const decoder = new TextDecoder();

const stage = (refuse?: Problem) => {
  const log: string[] = [];
  const states: AttachState[] = [];
  const paper: string[] = [];
  const sinks: TermSink[] = [];
  const timers: { fn: () => void; off: boolean }[] = [];
  const drawn: string[] = [];
  const terminal = attach({
    open(size, sink) {
      sinks.push(sink);
      const id = sinks.length;
      log.push(`open ${size.cols}x${size.rows}`);
      if (refuse !== undefined) sink.end(refuse);
      return {
        write: (data) => void log.push(`write ${id} ${data}`),
        size: (cols, rows) => void log.push(`size ${id} ${cols}x${rows}`),
        close: () => void log.push(`close ${id}`),
      };
    },
    paper: {
      write(bytes, drawn) {
        paper.push(decoder.decode(bytes));
        drawn();
      },
      wipe: () => void paper.push('<wipe>'),
    },
    onState: (state) => void states.push(state),
    later(fn) {
      const timer = { fn, off: false };
      timers.push(timer);
      return () => {
        timer.off = true;
      };
    },
  });
  return {
    terminal,
    log,
    states,
    paper,
    sinks,
    timers,
    drawn,
    say: (index: number, text: string) =>
      sinks[index]?.data(encoder.encode(text), () => void drawn.push(text)),
    last: () => states.at(-1),
  };
};

const small = { cols: 80, rows: 24 };
const large = { cols: 120, rows: 40 };
const offline: Problem = { code: 'offline', message: 'The server does not answer.' };

test('a refusal is said, and nothing is tried again until somebody asks', () => {
  const gone: Problem = { code: 'not_found', message: 'That session is gone.' };
  const it = stage(gone);
  it.terminal.size(small);
  expect(it.last()).toEqual({ at: 'ended', why: gone, code: null });
  it.terminal.type('ls\r');
  it.terminal.way(false);
  it.terminal.way(true);
  it.terminal.size(large);
  expect(it.log).toEqual(['open 80x24']);
  it.terminal.again();
  expect(it.log).toEqual(['open 80x24', 'open 120x40']);
  expect(it.timers).toHaveLength(0);
});

test('it opens with its first size, and tells a new one once', () => {
  const it = stage();
  it.terminal.again();
  it.terminal.claim();
  expect(it.log).toEqual([]);
  it.terminal.size(small);
  expect(it.last()).toEqual({ at: 'opening' });
  it.terminal.size({ ...small });
  it.terminal.size(large);
  it.sinks[0]?.open();
  expect(it.last()).toEqual({ at: 'live' });
  it.terminal.type('ls');
  it.terminal.claim();
  expect(it.log).toEqual(['open 80x24', 'size 1 120x40', 'write 1 ls', 'size 1 120x40']);
});

test('the first key after a pause claims the size, the ones after it do not', () => {
  const it = stage();
  it.terminal.size(small);
  it.sinks[0]?.open();
  it.log.length = 0;
  it.terminal.here();
  it.terminal.here();
  expect(it.log).toEqual(['size 1 80x24']);
  // Each key starts the pause anew.
  expect(it.timers.map(({ off }) => off)).toEqual([true, false]);
  it.timers.at(-1)?.fn();
  it.terminal.here();
  expect(it.log).toEqual(['size 1 80x24', 'size 1 80x24']);
  it.terminal.dispose();
  expect(it.timers.every(({ off }, index) => off || index === 1)).toBe(true);
});

test('what is drawn is said, and what came for an older terminal is not', () => {
  const it = stage();
  it.terminal.size(small);
  it.sinks[0]?.open();
  it.say(0, 'one');
  expect(it.drawn).toEqual(['one']);
  it.terminal.dispose();
  it.say(0, 'late');
  expect(it.drawn).toEqual(['one']);
});

test('attached anew: the old screen stays until the new one is here', () => {
  const it = stage();
  it.terminal.size(small);
  it.sinks[0]?.open();
  it.say(0, 'one');
  it.terminal.way(false);
  expect(it.last()).toEqual({ at: 'lost' });
  it.terminal.way(true);
  it.sinks[0]?.open();
  expect(it.last()).toEqual({ at: 'live' });
  expect(it.paper).toEqual(['one']);
  it.say(0, 'one');
  it.say(0, 'two');
  expect(it.paper).toEqual(['one', '<wipe>', 'one', 'two']);
  expect(it.log).toEqual(['open 80x24']);
});

test('the server goes away under it: opened again by itself', () => {
  const it = stage();
  it.terminal.size(small);
  it.sinks[0]?.open();
  it.say(0, 'one');
  it.sinks[0]?.end(offline);
  expect(it.last()).toEqual({ at: 'lost' });
  it.timers[0]?.fn();
  expect(it.log).toEqual(['open 80x24', 'open 80x24']);
  it.sinks[1]?.open();
  it.say(1, 'two');
  expect(it.paper).toEqual(['one', '<wipe>', 'two']);
});

test('the server is known to be away: it waits for it, not for the clock', () => {
  const it = stage();
  it.terminal.size(small);
  it.sinks[0]?.end(offline);
  it.terminal.way(false);
  it.timers[0]?.fn();
  expect(it.log).toEqual(['open 80x24']);
  it.terminal.way(true);
  expect(it.log).toEqual(['open 80x24', 'open 80x24']);
  expect(it.timers[0]?.off).toBe(true);
});

test('a shell that broke stays with its code; one that was left is over', () => {
  const ends = (typed: string, code?: number, pass = false): AttachState | undefined => {
    const it = stage();
    it.terminal.size(small);
    it.sinks[0]?.open();
    // As somebody types: one key after the other.
    for (const key of typed) it.terminal.type(key);
    if (pass) it.timers.at(-1)?.fn();
    it.sinks[0]?.end(undefined, code);
    return it.last();
  };
  const broke = (code: number): AttachState => ({ at: 'ended', why: null, code });
  // Killed, or it never started.
  expect(ends('', 137)).toEqual(broke(137));
  expect(ends('ls', 1)).toEqual(broke(1));
  // `exit` after a command that failed, and Ctrl-D: the code is not its own.
  expect(ends('exit\r', 127)).toEqual({ at: 'left' });
  expect(ends('\x04', 130)).toEqual({ at: 'left' });
  // Killed by a server without memory, soon after Enter: only a word of leaving says it was meant.
  expect(ends('make\r', 137)).toEqual(broke(137));
  expect(ends('exit\rmake\r', 137)).toEqual(broke(137));
  for (const line of [
    'echo exit',
    'git commit -m exit 1',
    `make ${' '.repeat(20)}exit`,
    'exit-all',
  ]) {
    expect(ends(`${line}\r`, 137)).toEqual(broke(137));
  }
  expect(ends('make\rexit\r', 137)).toEqual({ at: 'left' });
  expect(ends(' logout \r', 137)).toEqual({ at: 'left' });
  expect(ends('exit 137\r', 137)).toEqual({ at: 'left' });
  expect(ends('\x04', 137)).toEqual({ at: 'left' });
  // Enter was long ago: that was the start of what broke.
  expect(ends('make\r', 137, true)).toEqual(broke(137));
  expect(ends('', 0)).toEqual({ at: 'left' });
  // Closed somewhere else, or an older relay.
  expect(ends('')).toEqual({ at: 'left' });
});

test('Enter while it is lost tries now, and not a second time after the pause', () => {
  const it = stage();
  it.terminal.size(small);
  it.sinks[0]?.end(offline);
  it.terminal.again();
  expect(it.log).toEqual(['open 80x24', 'open 80x24']);
  expect(it.timers[0]?.off).toBe(true);
  it.terminal.again();
  expect(it.log).toHaveLength(2);
});

test('the shell ends; what it still says is not heard', () => {
  const it = stage();
  it.terminal.size(small);
  it.sinks[0]?.open();
  it.sinks[0]?.end();
  expect(it.last()).toEqual({ at: 'left' });
  it.say(0, 'late');
  it.sinks[0]?.open();
  it.sinks[0]?.end();
  expect(it.paper).toEqual([]);
  expect(it.states).toHaveLength(3);
});

test('closed by the page', () => {
  const it = stage();
  it.terminal.size(small);
  it.terminal.dispose();
  expect(it.log).toEqual(['open 80x24', 'close 1']);
  it.terminal.size(large);
  it.terminal.way(false);
  expect(it.log).toEqual(['open 80x24', 'close 1']);
  expect(it.states).toHaveLength(1);
});

test('what is typed before it is there arrives with it, and only then', () => {
  const it = stage();
  it.terminal.type('l');
  it.terminal.size(small);
  it.terminal.type('s\r');
  expect(it.log).toEqual(['open 80x24']);
  it.sinks[0]?.open();
  it.terminal.type('x');
  expect(it.log).toEqual(['open 80x24', 'write 1 ls\r', 'write 1 x']);
});

test('into a line that broke nothing is typed: what runs there may be another by now', () => {
  const it = stage();
  it.terminal.size(small);
  it.sinks[0]?.open();
  it.say(0, '$ ');
  it.sinks[0]?.end(offline);
  it.terminal.type('rm x\r');
  it.timers.at(-1)?.fn();
  it.terminal.type('rm y\r');
  it.sinks[1]?.open();
  expect(it.log).toEqual(['open 80x24', 'open 80x24']);
});

test('typed before a refusal is not kept for the next try', () => {
  const it = stage({ code: 'busy', message: 'The server takes no more.' });
  it.terminal.type('ls\r');
  it.terminal.size(small);
  expect(it.last()).toMatchObject({ at: 'ended' });
  it.terminal.again();
  it.sinks[1]?.open();
  expect(it.log).toEqual(['open 80x24', 'open 80x24']);
});
