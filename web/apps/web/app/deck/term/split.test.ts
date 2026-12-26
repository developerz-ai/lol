import { describe, expect, test } from 'bun:test';
import {
  beyond,
  grown,
  heirOf,
  only,
  panesOf,
  placed,
  readTree,
  renamed,
  resized,
  type Side,
  split,
  type Tree,
} from './split';

/** `a` on the left; on the right `b` above `c` and `d`, which stand side by side. */
const tree: Tree = split(split(split('a', 'a', 'row', 'b'), 'b', 'column', 'c'), 'c', 'row', 'd');

const roomOf = (of: Tree, pane: string) =>
  placed(of).panes.find((each) => each.pane === pane)?.room;

describe('what is kept in a browser is read with care', () => {
  test('anything that is no tree is none', () => {
    const half = { way: 'row', at: 0.5, first: 'a' };
    for (const value of [null, 7, '', [], {}, half, { ...half, second: 3 }]) {
      expect(readTree(value)).toBeUndefined();
    }
    expect(readTree({ ...half, second: 'b', way: 'round' })).toBeUndefined();
    // The same terminal cannot stand in two places.
    expect(readTree({ ...half, second: 'a' })).toBeUndefined();
  });

  test('also one that is far too deep', () => {
    let deep: unknown = 'p0';
    for (let n = 1; n < 5000; n += 1) deep = { way: 'row', at: 0.5, first: `p${n}`, second: deep };
    expect(readTree(deep)).toBeUndefined();
  });

  test('a share that leaves nothing of a pane is put right', () => {
    const read = readTree({ way: 'row', at: 40, first: 'a', second: 'b' });
    expect(roomOf(read as Tree, 'b')?.w).toBeGreaterThan(0.04);
    expect(readTree({ way: 'row', at: Number.NaN, first: 'a', second: 'b' })).toBeUndefined();
    expect(readTree(JSON.parse(JSON.stringify(tree)))).toEqual(tree);
  });
});

test('a pane that is not there changes nothing, and not the tree itself', () => {
  expect(split(tree, 'x', 'row', 'y')).toBe(tree);
  expect(only(tree, () => true)).toBe(tree);
  expect(renamed(tree, 'x', 'y')).toBe(tree);
  expect(resized(tree, '12', 0.3)).toBe(tree);
  expect(grown(tree, 'x', 0.1)).toBe(tree);
  expect(heirOf(tree, 'x')).toBeUndefined();
  expect(beyond(tree, 'x', 'left')).toBeUndefined();
});

test('panes tile the room: nothing is lost, nothing lies on another', () => {
  expect(panesOf(tree)).toEqual(['a', 'b', 'c', 'd']);
  expect(placed(tree).panes).toEqual([
    { pane: 'a', room: { x: 0, y: 0, w: 0.5, h: 1 } },
    { pane: 'b', room: { x: 0.5, y: 0, w: 0.5, h: 0.5 } },
    { pane: 'c', room: { x: 0.5, y: 0.5, w: 0.25, h: 0.5 } },
    { pane: 'd', room: { x: 0.75, y: 0.5, w: 0.25, h: 0.5 } },
  ]);
  expect(placed(tree).lines).toEqual([
    { path: '', way: 'row', at: 0.5, room: { x: 0, y: 0, w: 1, h: 1 } },
    { path: '2', way: 'column', at: 0.5, room: { x: 0.5, y: 0, w: 0.5, h: 1 } },
    { path: '22', way: 'row', at: 0.5, room: { x: 0.5, y: 0.5, w: 0.5, h: 0.5 } },
  ]);
  expect(placed('a')).toEqual({
    panes: [{ pane: 'a', room: { x: 0, y: 0, w: 1, h: 1 } }],
    lines: [],
  });
});

test('one that goes leaves its room to the other half, and the rest where it was', () => {
  const left = only(tree, (pane) => pane !== 'c') as Tree;
  expect(roomOf(left, 'd')).toEqual({ x: 0.5, y: 0.5, w: 0.5, h: 0.5 });
  expect(roomOf(left, 'a')).toEqual(roomOf(tree, 'a'));
  expect(only(tree, (pane) => pane === 'd')).toBe('d');
  expect(only(tree, () => false)).toBeUndefined();
});

test('the neighbour across the line gets the focus', () => {
  expect(heirOf(tree, 'd')).toBe('c');
  expect(heirOf(tree, 'c')).toBe('d');
  // Above `c` and `d`: the first of the two that touch it.
  expect(heirOf(tree, 'b')).toBe('c');
  expect(heirOf(tree, 'a')).toBe('b');
  // To the left of `d` in a row of three it is the one it touches, not the first.
  const row = split(split('a', 'a', 'row', 'd'), 'a', 'row', 'b');
  expect(heirOf(row, 'd')).toBe('b');
  expect(heirOf('a', 'a')).toBeUndefined();
});

test('an arrow goes to the pane that lies there, at the middle of the edge', () => {
  const go = (from: string, side: Side) => beyond(tree, from, side);
  expect(go('a', 'left')).toBeUndefined();
  expect(go('a', 'right')).toBe('c');
  expect(go('b', 'down')).toBe('d');
  expect(go('b', 'left')).toBe('a');
  expect(go('d', 'left')).toBe('c');
  expect(go('d', 'up')).toBe('b');
  expect(go('d', 'right')).toBeUndefined();
  // Whatever the shares are: in thirds the edges meet only nearly.
  const thirds = resized(split(split('a', 'a', 'row', 'b'), 'b', 'row', 'c'), '', 1 / 3);
  expect(beyond(thirds, 'a', 'right')).toBe('b');
  expect(beyond(thirds, 'c', 'left')).toBe('b');
});

test('a line moves the two halves beside it, and leaves something of both', () => {
  const moved = resized(tree, '2', 0.75);
  expect(roomOf(moved, 'b')?.h).toBe(0.75);
  expect(roomOf(moved, 'd')).toEqual({ x: 0.75, y: 0.75, w: 0.25, h: 0.25 });
  expect(roomOf(moved, 'a')).toEqual(roomOf(tree, 'a'));
  expect(roomOf(resized(tree, '', 0), 'a')?.w).toBeGreaterThan(0.04);
  expect(roomOf(resized(tree, '', 1), 'a')?.w).toBeLessThan(0.96);
});

test('a pane grows into its neighbour, on whichever side of the line it is', () => {
  expect(roomOf(grown(tree, 'a', 0.1), 'a')?.w).toBeCloseTo(0.6);
  expect(roomOf(grown(tree, 'd', 0.1), 'd')?.w).toBeCloseTo(0.3);
  expect(roomOf(grown(tree, 'b', -0.1), 'b')?.h).toBeCloseTo(0.4);
  expect(grown('a', 'a', 0.1)).toBe('a');
});

test('a pane that was only a place gets its terminal, in the same room', () => {
  const real = renamed(tree, 'c', 'r/s9');
  expect(panesOf(real)).toEqual(['a', 'b', 'r/s9', 'd']);
  expect(roomOf(real, 'r/s9')).toEqual(roomOf(tree, 'c'));
});
