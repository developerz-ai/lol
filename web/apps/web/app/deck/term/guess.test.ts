import { expect, test } from 'bun:test';
import { guessing } from './guess';

/** A line that takes `trip` ms, with a shell behind it that echoes or does not. */
const line = (trip = 700) => {
  let clock = 0;
  let row = 0;
  let before = '$ ';
  let echoes = true;
  const under: { readonly at: number; readonly write: () => void }[] = [];
  const guess = guessing(
    () => ({ row, before }),
    () => clock,
  );
  const later = (write: () => void): void => void under.push({ at: clock + trip, write });
  const pass = (ms: number): void => {
    for (const end = clock + ms; clock < end; ) {
      clock += 10;
      while ((under[0]?.at ?? Number.POSITIVE_INFINITY) <= clock) {
        under.shift()?.write();
        guess.drawn();
      }
    }
  };
  const says = (text: string): void => {
    const lines = text.split('\n');
    row += lines.length - 1;
    before = (lines.length > 1 ? '' : before) + (lines.at(-1) ?? '');
  };
  return {
    guess,
    pass,
    /** The program writes it, a trip from now. */
    prints: (text: string) => later(() => says(text)),
    hides: () => later(() => (echoes = false)),
    /** Types it at five letters a second; what showed after each one. */
    type: (text: string): string[] =>
      [...text].map((key) => {
        guess.typed(key);
        later(() => {
          if (!echoes) return;
          if (key === '\x7f') before = before.slice(0, -1);
          else says(key === '\r' ? '\n' : key);
        });
        pass(200);
        return guess.ahead();
      }),
    shown: () => before,
  };
};

test('a password never shows, however well the line before it was known', () => {
  const it = line();
  it.type('sudo ls');
  it.pass(2000);
  expect(it.type('a b').at(-1)).not.toBe('');
  it.type('\r');
  it.prints('[sudo] password for ada: ');
  it.hides();
  // Begun at once, while the echo of the command is still on its way, and gone on after the prompt.
  expect(it.type('sudo hunter2 sudo ls').filter((shown) => shown !== '')).toEqual([]);
  it.pass(5000);
  expect(it.type('more\r').filter((shown) => shown !== '')).toEqual([]);
});

test('nor does one that is typed ahead of the prompt that asks for it', () => {
  const it = line();
  it.type('sudo ls\r');
  it.pass(800);
  // sudo is at work and has not asked: the terminal itself still echoes, on a line with no prompt.
  expect(it.type('hunte').filter((shown) => shown !== '')).toEqual([]);
  it.hides();
  it.prints('[sudo] password for ada: ');
  expect(it.type('r2se\r').filter((shown) => shown !== '')).toEqual([]);
});

test('from the second echo on, each letter shows at once, and goes when it is there', () => {
  const it = line();
  const on = ['', '', '', '', 't s', ' st', 'sta', 'tat', 'atu', 'tus'];
  expect(it.type('git status')).toEqual(on);
  it.pass(1000);
  expect([it.shown(), it.guess.ahead()]).toEqual(['$ git status', '']);
});

test('a letter taken back before it was there is gone at once', () => {
  const it = line();
  it.type('echo ');
  it.pass(1000);
  expect(it.type('hx').at(-1)).toBe('hx');
  expect(it.type('\x7f').at(-1)).toBe('h');
  expect(it.type('i').at(-1)).toBe('i'); // the first of them is there by now
  it.pass(1000);
  expect([it.shown(), it.guess.ahead()]).toEqual(['$ echo hi', '']);
});

test('a line that is quick enough is left alone', () => {
  const it = line(40);
  expect(it.type('git status').join('')).toBe('');
});

test('an arrow, Tab or a paste ends it until letters come back again', () => {
  for (const key of ['\x1b[A', '\t', 'pasted text']) {
    const it = line();
    it.type('git sta');
    it.pass(1000);
    expect(it.type('t').at(-1)).toBe('t');
    it.guess.typed(key);
    expect(it.guess.ahead()).toBe('');
    it.pass(3000);
    expect(it.type('us').join('')).toBe('');
  }
});

test('what the program writes itself puts an end to it, and the next letters begin anew', () => {
  const it = line();
  it.type('git st');
  it.pass(1000);
  it.prints('\nBroadcast message\n$ ');
  expect(it.type('at').at(-1)).toBe('at');
  it.pass(600);
  expect(it.guess.ahead()).toBe('');
  it.pass(4000);
  expect(it.type('ls -la').at(-1)).not.toBe('');
});

test('letters that nobody answers do not stand in the way of later ones', () => {
  const it = line();
  it.hides();
  it.pass(1000);
  it.type('qqq');
  const again = line();
  again.guess.typed('q'); // a program took it and wrote nothing
  again.pass(4000);
  again.prints('\n$ ');
  again.pass(1000);
  expect(again.type('git status').at(-1)).not.toBe('');
});
