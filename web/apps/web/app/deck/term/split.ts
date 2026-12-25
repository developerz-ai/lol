// How the panes of one tab share its room: a tree with two halves at each fork, as plain data. A
// change makes new nodes only on the way to where it happens; what did not change is the same
// object, so whoever compares sees that at once. `panes.tsx` draws it.

export type Pane = string;

/** `row`: side by side. `column`: one above the other. */
export type Way = 'row' | 'column';

export interface Fork {
  readonly way: Way;
  /** The first half's share of the room. */
  readonly at: number;
  readonly first: Tree;
  readonly second: Tree;
}

export type Tree = Pane | Fork;

/** In shares of the whole tab, 0 to 1. */
export interface Room {
  readonly x: number;
  readonly y: number;
  readonly w: number;
  readonly h: number;
}

/** What can be dragged between two halves. */
export interface Line {
  /** The way to its fork: `1` the first half, `2` the second. */
  readonly path: string;
  readonly way: Way;
  readonly at: number;
  /** Of both halves. */
  readonly room: Room;
}

export type Side = 'left' | 'right' | 'up' | 'down';

const LEAST = 0.05;
const share = (at: number): number => Math.min(1 - LEAST, Math.max(LEAST, at));

/** More than a member may have open at all. */
const MOST = 32;

const forked = (fork: Fork, first: Tree, second: Tree): Fork =>
  first === fork.first && second === fork.second ? fork : { ...fork, first, second };

export const panesOf = (tree: Tree): readonly Pane[] => {
  const found: Pane[] = [];
  const walk = (node: Tree): void => {
    if (typeof node === 'string') found.push(node);
    else {
      walk(node.first);
      walk(node.second);
    }
  };
  walk(tree);
  return found;
};

/** `pane` gives half of its room to `fresh`, which comes after it. */
export const split = (tree: Tree, pane: Pane, way: Way, fresh: Pane): Tree => {
  if (tree === pane) return { way, at: 0.5, first: pane, second: fresh };
  if (typeof tree === 'string') return tree;
  return forked(tree, split(tree.first, pane, way, fresh), split(tree.second, pane, way, fresh));
};

/** Without the panes that `stays` refuses: their room goes to the other half of their fork. */
export const only = (tree: Tree, stays: (pane: Pane) => boolean): Tree | undefined => {
  if (typeof tree === 'string') return stays(tree) ? tree : undefined;
  const first = only(tree.first, stays);
  const second = only(tree.second, stays);
  if (first === undefined) return second;
  return second === undefined ? first : forked(tree, first, second);
};

export const renamed = (tree: Tree, from: Pane, to: Pane): Tree => {
  if (typeof tree === 'string') return tree === from ? to : tree;
  return forked(tree, renamed(tree.first, from, to), renamed(tree.second, from, to));
};

/** Moves the line at `path`. */
export const resized = (tree: Tree, path: string, at: number): Tree => {
  if (typeof tree === 'string') return tree;
  if (path === '') return tree.at === share(at) ? tree : { ...tree, at: share(at) };
  const rest = path.slice(1);
  return path[0] === '1'
    ? forked(tree, resized(tree.first, rest, at), tree.second)
    : forked(tree, tree.first, resized(tree.second, rest, at));
};

const halves = ({ way, at }: Fork, { x, y, w, h }: Room): readonly [Room, Room] =>
  way === 'row'
    ? [
        { x, y, w: w * at, h },
        { x: x + w * at, y, w: w * (1 - at), h },
      ]
    : [
        { x, y, w, h: h * at },
        { x, y: y + h * at, w, h: h * (1 - at) },
      ];

/** Where each pane and each line is. */
export const placed = (
  tree: Tree,
): {
  readonly panes: readonly { readonly pane: Pane; readonly room: Room }[];
  readonly lines: readonly Line[];
} => {
  const panes: { pane: Pane; room: Room }[] = [];
  const lines: Line[] = [];
  const walk = (node: Tree, room: Room, path: string): void => {
    if (typeof node === 'string') {
      panes.push({ pane: node, room });
      return;
    }
    const [first, second] = halves(node, room);
    lines.push({ path, way: node.way, at: node.at, room });
    walk(node.first, first, `${path}1`);
    walk(node.second, second, `${path}2`);
  };
  walk(tree, { x: 0, y: 0, w: 1, h: 1 }, '');
  return { panes, lines };
};

/** Shares of shares: two edges that are one differ by a hair. */
const near = (a: number, b: number): boolean => Math.abs(a - b) < 1e-9;

/** The pane on that side: of several the one that lies at the middle of the edge. */
export const beyond = (tree: Tree, pane: Pane, side: Side): Pane | undefined => {
  const { panes } = placed(tree);
  const from = panes.find((each) => each.pane === pane)?.room;
  if (from === undefined) return undefined;
  const middle = { x: from.x + from.w / 2, y: from.y + from.h / 2 };
  const across = side === 'left' || side === 'right';
  return panes.find(({ room }) => {
    const inLine = across
      ? room.y <= middle.y + 1e-9 && middle.y + 1e-9 < room.y + room.h
      : room.x <= middle.x + 1e-9 && middle.x + 1e-9 < room.x + room.w;
    if (!inLine) return false;
    if (side === 'left') return near(room.x + room.w, from.x);
    if (side === 'right') return near(room.x, from.x + from.w);
    if (side === 'up') return near(room.y + room.h, from.y);
    return near(room.y, from.y + from.h);
  })?.pane;
};

/** The fork right above a pane, and which half the pane is. */
const above = (
  tree: Tree,
  pane: Pane,
  path = '',
): { readonly fork: Fork; readonly path: string; readonly isFirst: boolean } | undefined => {
  if (typeof tree === 'string') return undefined;
  if (tree.first === pane) return { fork: tree, path, isFirst: true };
  if (tree.second === pane) return { fork: tree, path, isFirst: false };
  return above(tree.first, pane, `${path}1`) ?? above(tree.second, pane, `${path}2`);
};

/** Who gets the focus when `pane` goes: the one that lay beside it, across the line. */
export const heirOf = (tree: Tree, pane: Pane): Pane | undefined => {
  const found = above(tree, pane);
  if (found === undefined) return undefined;
  const { fork, isFirst } = found;
  let node = isFirst ? fork.second : fork.first;
  while (typeof node !== 'string') {
    // Of a row beside a row the near end; of what lies across it the first.
    node = node.way === fork.way && !isFirst ? node.second : node.first;
  }
  return node;
};

/** Larger by that share of the two halves it is one of; smaller below 0. */
export const grown = (tree: Tree, pane: Pane, by: number): Tree => {
  const found = above(tree, pane);
  if (found === undefined) return tree;
  return resized(tree, found.path, found.fork.at + (found.isFirst ? by : -by));
};

/** What a browser kept: `undefined` for anything that is no tree of panes, each there once. */
export const readTree = (value: unknown, seen: Set<Pane> = new Set()): Tree | undefined => {
  if (typeof value === 'string') {
    if (value === '' || seen.has(value) || seen.size >= MOST) return undefined;
    seen.add(value);
    return value;
  }
  if (typeof value !== 'object' || value === null) return undefined;
  const { way, at, first, second } = value as Readonly<Record<string, unknown>>;
  if ((way !== 'row' && way !== 'column') || typeof at !== 'number' || Number.isNaN(at)) {
    return undefined;
  }
  // The first half is read before the second: a tree that hangs to one side ends at `MOST`.
  const one = readTree(first, seen);
  const two = one === undefined ? undefined : readTree(second, seen);
  return one === undefined || two === undefined
    ? undefined
    : { way, at: share(at), first: one, second: two };
};
