import { expect, test } from 'bun:test';
import type { AttachState } from './attach';
import type { LiveTerminal, Owner } from './live';
import { createPool, KEPT_MS, MOST } from './pool';

/** Terminals that say what is done to them, and a clock that runs when the test says so. */
const stage = () => {
  const log: string[] = [];
  const timers = new Set<{ readonly run: () => void; readonly ms: number }>();
  const pool = createPool((run, ms) => {
    const timer = { run, ms };
    timers.add(timer);
    return () => void timers.delete(timer);
  });
  const make = (name: string, at: AttachState['at'] = 'live') => {
    let owner: Owner | undefined;
    const terminal = {
      paper: { show: (on: boolean) => log.push(`${name} drawn ${on}`) },
      attached: { type: (text: string) => log.push(`${name} types ${text}`) },
      state: () => ({ at }),
      give: (next: Owner) => {
        owner = next;
      },
      dispose: () => log.push(`${name} gone`),
    } as unknown as LiveTerminal;
    return { terminal, owner: () => owner as Owner };
  };
  return { pool, log, timers, make };
};

test('one that is put away is not drawn, stays open, and comes back once', () => {
  const { pool, log, timers, make } = stage();
  const { terminal, owner } = make('a');
  pool.put('r/a', terminal);
  // A program that asks its terminal something gets its answer.
  owner().typed('\x1b[0n');
  owner().became({ at: 'lost' });
  owner().became({ at: 'live' });
  expect(log).toEqual(['a drawn false', 'a types \x1b[0n']);
  expect(pool.take('r/a')).toBe(terminal);
  expect(pool.take('r/a')).toBeUndefined();
  expect(timers.size).toBe(0);
  expect(log).not.toContain('a gone');
});

test('a program in one that nobody sees copies nothing, opens nothing and asks for no path', async () => {
  const { pool, log, make } = stage();
  const { terminal, owner } = make('a');
  pool.put('r/a', terminal);
  const before = [...log];
  const { font, copy, visit, paths } = owner();
  font(12);
  copy('sha');
  visit('https://a.example/');
  paths.open({ path: '/w/a.ts', kind: 'file', root: '/w' }, 1);
  expect([paths.dirs(), await paths.find(['/w'], ['a.ts'])]).toEqual([[], []]);
  expect(log).toEqual(before);
});

test('nothing is kept of one that is over, when it is put away or later', () => {
  const { pool, log, make } = stage();
  pool.put('r/a', make('a', 'ended').terminal);
  const b = make('b');
  pool.put('r/b', b.terminal);
  b.owner().became({ at: 'left' });
  expect([pool.take('r/a'), pool.take('r/b')]).toEqual([undefined, undefined]);
  expect(log).toEqual(['a gone', 'b drawn false', 'b gone']);
});

test('the one that was left first goes first, and all go after a while', () => {
  const { pool, log, timers, make } = stage();
  for (let at = 0; at <= MOST; at += 1) pool.put(`r/${at}`, make(String(at)).terminal);
  expect(log.filter((line) => line.endsWith('gone'))).toEqual(['0 gone']);
  const [first] = timers;
  expect(first?.ms).toBe(KEPT_MS);
  first?.run();
  expect(log.at(-1)).toBe('1 gone');
  expect(pool.clear()).toBe(MOST - 1);
  expect(pool.clear()).toBe(0);
  expect(timers.size).toBe(0);
});

test('a second one on the same session takes the place of the first', () => {
  const { pool, log, make } = stage();
  const [first, second] = [make('first'), make('second')];
  pool.put('r/a', first.terminal);
  pool.put('r/a', second.terminal);
  expect(log).toContain('first gone');
  expect(pool.take('r/a')).toBe(second.terminal);
});
