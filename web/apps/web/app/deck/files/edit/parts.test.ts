import { expect, test } from 'bun:test';
import { type Painted, repaint } from '../paint';
import { PART, type Part, partsOf } from './parts';

const textOf = (parts: readonly Part[]): string =>
  parts
    .map(
      ({ lines, end }) =>
        lines.map((line) => line.map(([, words]) => words).join('')).join('\n') + end,
    )
    .join('');

const file = (length: number): string =>
  Array.from({ length }, (_, n) => `const a${n} = ${n};`).join('\n');

/** Typed into one after the other: what is drawn after each. */
const typing = (start: string) => {
  let painted: Painted = repaint(start, 'script');
  let parts = partsOf(painted.lines);
  return {
    parts: () => parts,
    /** Answers which parts are drawn anew. */
    to: (text: string): readonly number[] => {
      const lines = new Map(parts.map((part) => [part.key, part.lines]));
      painted = repaint(text, 'script', painted);
      parts = partsOf(painted.lines, parts);
      expect(textOf(parts)).toBe(text);
      expect(parts.map(({ from }) => from)).toEqual(
        parts.map((_, n) => parts.slice(0, n).reduce((sum, each) => sum + each.lines.length, 0)),
      );
      expect(new Set(parts.map(({ key }) => key)).size).toBe(parts.length);
      return parts.filter(({ key, lines: own }) => lines.get(key) !== own).map(({ key }) => key);
    },
  };
};

test('a letter draws its own part anew and no other, and so does a line more or less', () => {
  const text = file(5 * PART);
  const it = typing(text);
  expect(it.parts().map(({ lines }) => lines.length)).toEqual(Array(5).fill(PART));
  expect(it.to(text.replace('a200 ', 'b200 '))).toEqual([2]);
  expect(it.to(text.replace('const a200 ', '\nconst a200 '))).toEqual([2]);
  expect(it.parts().map(({ from }) => from)).toEqual([0, 80, 160, 241, 321]);
  expect(it.to(text.replace('const a200 = 200;\n', ''))).toEqual([2]);
});

test('a comment that is opened draws what is below it, until it is closed', () => {
  const text = file(4 * PART);
  const it = typing(text);
  const open = text.replace('const a100 ', '/* const a100 ');
  expect(it.to(open)).toHaveLength(3);
  expect(it.to(open.replace('const a110 ', '*/ const a110 '))).toHaveLength(3);
  expect(it.to(open.replace('const a110 ', '*/ const b110 '))).toHaveLength(1);
});

test('parts grow, are cut when they are too long, and go', () => {
  const it = typing('');
  expect(it.parts()).toEqual([{ key: 0, from: 0, lines: [[]], end: '' }]);
  it.to(file(2 * PART));
  expect(it.parts()).toHaveLength(1);
  it.to(`\n${file(2 * PART)}`);
  expect(it.parts().map(({ lines }) => lines.length)).toEqual([PART, PART, 1]);
  it.to('');
  expect(it.parts()).toHaveLength(1);
});

test('one line many times over is told apart', () => {
  const it = typing('\n'.repeat(3 * PART));
  it.to('\n'.repeat(3 * PART - 1));
  it.to(`${'\n'.repeat(PART)}x${'\n'.repeat(2 * PART)}`);
  it.to('\n'.repeat(4 * PART));
});
