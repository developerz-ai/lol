import { expect, test } from 'bun:test';
import { NEAR, pace, SILENT_MS, SLOW_MS, WINDOW } from './pace';

const stage = (drawn = true) => {
  const log: string[] = [];
  const timers = new Set<{ fn: () => void; ms: number }>();
  const held = (name: string) => ({
    pause: () => void log.push(`${name} pause`),
    resume: () => void log.push(`${name} resume`),
  });
  const it = pace({
    pipe: held('pipe'),
    ...(drawn ? { screen: held('screen') } : {}),
    later(fn, ms) {
      const timer = { fn, ms };
      timers.add(timer);
      return () => void timers.delete(timer);
    },
  });
  return {
    ...it,
    log,
    timers,
    /** The time of every clock of that length is up. */
    pass(ms: number) {
      for (const timer of [...timers]) {
        if (timer.ms !== ms || !timers.delete(timer)) continue;
        timer.fn();
      }
    },
  };
};

test('a page that never tells what it drew is held for nothing', () => {
  const it = stage();
  for (let i = 0; i < 100; i += 1) it.sent(WINDOW);
  it.asked();
  it.answered();
  expect(it.timers.size).toBe(0);
  expect(it.log).toEqual([]);
  // Its socket is another matter.
  it.pause();
  it.pause();
  it.resume();
  expect(it.log).toEqual(['pipe pause', 'pipe resume']);
});

test('no more than a window is on its way, and nothing is lost on a quick line', () => {
  const it = stage();
  it.seen(0);
  it.sent(WINDOW);
  expect(it.log).toEqual([]);
  it.sent(1);
  expect(it.log).toEqual(['pipe pause']);
  it.seen(1);
  it.seen(WINDOW);
  expect(it.log).toEqual(['pipe pause', 'pipe resume']);
  expect(it.timers.size).toBe(0);
});

test('typed into a flood that hides what it did: the old output is let go', () => {
  const it = stage();
  it.seen(0);
  it.sent(WINDOW + NEAR);
  it.asked();
  expect(it.log).toEqual(['pipe pause']);
  it.pass(SLOW_MS);
  expect(it.log).toEqual(['pipe pause', 'screen pause', 'pipe resume']);
  // It is on its way already.
  it.asked();
  it.seen(WINDOW);
  expect(it.log).toHaveLength(3);
  it.seen(WINDOW + 1);
  expect(it.log.at(-1)).toBe('screen resume');
  it.seen(WINDOW + NEAR);
  expect(it.timers.size).toBe(0);
  // And again, for a flood that goes on.
  it.sent(NEAR);
  it.asked();
  it.pass(SLOW_MS);
  expect(it.log.at(-1)).toBe('screen pause');
});

test('whoever only watches loses nothing, however slow the line is', () => {
  const it = stage();
  it.seen(0);
  it.sent(WINDOW);
  it.pass(SLOW_MS);
  it.seen(1);
  it.sent(1);
  it.pass(SLOW_MS);
  expect(it.log).toEqual([]);
});

test('a key whose effect is drawn in time lets nothing go', () => {
  const it = stage();
  it.seen(0);
  it.sent(NEAR);
  it.asked();
  it.asked();
  it.sent(NEAR);
  it.answered();
  // The oldest one counts, and it is where the stream was when tmux took it.
  it.answered();
  it.sent(NEAR);
  expect(it.log).toEqual([]);
  it.seen(NEAR + 1);
  it.pass(SLOW_MS);
  expect(it.log).toEqual([]);
  // The next one is waited for as well.
  it.asked();
  it.pass(SLOW_MS);
  expect(it.log).toEqual(['screen pause']);
});

test('a server that is slow to answer is no flood', () => {
  const it = stage();
  it.seen(0);
  it.sent(10);
  it.asked();
  it.pass(SLOW_MS);
  expect(it.log).toEqual([]);
  // Its late answer belongs to a key nobody waits for any more.
  it.answered();
  expect(it.timers.size).toBe(0);
});

test("somebody's own session is only held: we cannot draw its screen", () => {
  const it = stage(false);
  it.seen(0);
  it.sent(WINDOW + 1);
  it.asked();
  it.pass(SLOW_MS);
  expect(it.log).toEqual(['pipe pause']);
  it.seen(NEAR);
  expect(it.log).toEqual(['pipe pause', 'pipe resume']);
});

test('a lost word holds nothing for good', () => {
  const it = stage(false);
  it.seen(0);
  it.sent(WINDOW + 1);
  it.pass(SILENT_MS);
  expect(it.log).toEqual(['pipe pause', 'pipe resume']);
  it.sent(WINDOW);
  expect(it.log).toHaveLength(2);
  // It tells again, and counts again.
  it.seen(1);
  expect(it.log.at(-1)).toBe('pipe pause');

  const drawn = stage();
  drawn.seen(0);
  drawn.sent(NEAR);
  drawn.asked();
  drawn.pass(SLOW_MS);
  drawn.pass(SILENT_MS);
  expect(drawn.log).toEqual(['screen pause', 'screen resume']);
});

test('a number that goes back or beyond what was sent changes nothing', () => {
  const it = stage();
  it.seen(Number.MAX_SAFE_INTEGER);
  it.sent(WINDOW);
  it.seen(WINDOW);
  it.seen(5);
  it.sent(WINDOW);
  expect(it.log).toEqual([]);
  it.sent(1);
  expect(it.log).toEqual(['pipe pause']);
});

test('a full socket and a page that is behind: the stream goes on when both are over', () => {
  const it = stage();
  it.seen(0);
  it.sent(WINDOW + 1);
  it.pause();
  it.seen(WINDOW);
  expect(it.log).toEqual(['pipe pause']);
  it.resume();
  expect(it.log).toEqual(['pipe pause', 'pipe resume']);
});

test('at its end no clock is left', () => {
  const it = stage();
  it.seen(0);
  it.sent(WINDOW);
  it.asked();
  expect(it.timers.size).toBe(2);
  it.end();
  expect(it.timers.size).toBe(0);
});
