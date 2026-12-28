import { describe, expect, test } from 'bun:test';
import { Progress } from './progress';

const bytes = (text: string): Uint8Array => new TextEncoder().encode(text);

/** A step's progress on a clock the test moves; `said` is all it wrote. */
const step = (columns: number) => {
  const said: string[] = [];
  let ms = 0;
  const progress = new Progress('debug build', 'tmp/lol/test/last/02.log', {
    columns,
    write: (text) => said.push(text),
    now: () => ms,
  });
  return {
    progress,
    said,
    after: (seconds: number, output = ''): string | undefined => {
      progress.push(bytes(output));
      ms = seconds * 1000;
      progress.tick();
      return said.at(-1);
    },
  };
};

describe('on a terminal', () => {
  test("one line, drawn over itself: the step, its time, the command's newest line", () => {
    const { progress, said, after } = step(80);
    expect(after(1, '[1/622] a.cpp\n[2/622] b.c')).toBe('\r\x1b[K  debug build 1s · [1/622] a.cpp');
    expect(after(2, 'pp\n')).toBe('\r\x1b[K  debug build 2s · [2/622] b.cpp');
    expect(after(75)).toBe('\r\x1b[K  debug build 1m15s · [2/622] b.cpp');
    progress[Symbol.dispose]();
    expect(said.at(-1)).toBe('\r\x1b[K'); // the step's own line comes next
    expect(said.join('')).not.toContain('\n');
  });

  test('a long line is cut before it wraps, and a compiler cannot colour the terminal', () => {
    const { progress, after } = step(40);
    using _ = progress;
    const line = after(3, `\x1b[31m[7/9] ${'x'.repeat(200)}\x1b[0m\n`) ?? '';
    expect(line.slice('\r\x1b[K'.length)).toHaveLength(39);
    expect(line).toContain('· [7/9] xxx');
    expect(line).not.toContain('\x1b[31m');
  });
});

describe('without a terminal', () => {
  test('a quick step says nothing; a slow one says how far it is after 1, 2, 4 minutes', () => {
    const { progress, said, after } = step(0);
    after(59, '[8/622] a.cpp\n');
    expect(said).toEqual([]);
    after(60, '[9/622] b.cpp\n');
    after(119, '[100/622] c.cpp\n');
    after(120, '[124/620] d.cpp\n');
    after(250, '[620/620] linked\n');
    after(470);
    progress[Symbol.dispose]();
    const log = 'log tmp/lol/test/last/02.log\n';
    expect(said).toEqual([
      `  debug build: still at it after 1m0s · [9/622] b.cpp · ${log}`,
      `  debug build: still at it after 2m0s, 8m left at this rate · [124/620] d.cpp · ${log}`,
      `  debug build: still at it after 4m10s · [620/620] linked · ${log}`,
    ]);
  });

  test("of vcpkg's lines the package it is at, not the last thing it said of it", () => {
    const { progress, after } = step(0);
    using _ = progress;
    const out =
      'Compiler found: g++\nInstalling 4/71 openssl:x64-linux@3.5.10...\n-- Extracting source\n';
    expect(after(60, out)).toContain('1m0s · Installing 4/71 openssl:x64-linux@3.5.10... · log');
    expect(after(120, '-- Configuring done\n')).toContain('Installing 4/71 openssl');
  });
});
