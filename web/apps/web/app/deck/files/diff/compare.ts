// Which entries of two lists differ, as few as can be found in the time there is. They are the lines
// of a file, or the words of a line.

/** 1 where an entry is only on this side. Those that are left pair up, first with first. */
export interface Differs {
  readonly was: Uint8Array;
  readonly now: Uint8Array;
}

/** Almost always it is a few places in a file: they are found before anything else is worked out. */
const FEW_EDITS = 64;
/** As many edits are looked for in one go. Then the lists are cut in parts, which is less exact. */
const MOST_EDITS = 256;
/** Steps in all, some 20 ms. What is not compared by then differs. */
const MOST_STEPS = 4_000_000;
/** Of those as many for a part where nothing holds the lists in place: they are the slow ones. */
const MOST_ONWARDS = 1_000_000;

/** A part of both lists. */
interface Box {
  readonly a: number;
  readonly aEnd: number;
  readonly b: number;
  readonly bEnd: number;
}

/** The entries themselves, or a number for each of them. */
type List = readonly string[] | Int32Array;

interface Work {
  readonly was: List;
  readonly now: List;
  readonly differs: Differs;
  steps: number;
}

/** Of a box what is left without the entries both begin and end with. */
const cut = ({ was, now }: Work, box: Box): Box => {
  let { a, aEnd, b, bEnd } = box;
  while (a < aEnd && b < bEnd && was[a] === now[b]) {
    a += 1;
    b += 1;
  }
  while (a < aEnd && b < bEnd && was[aEnd - 1] === now[bEnd - 1]) {
    aEnd -= 1;
    bEnd -= 1;
  }
  return { a, aEnd, b, bEnd };
};

const allOf = ({ differs }: Work, { a, aEnd, b, bEnd }: Box): void => {
  differs.was.fill(1, a, aEnd);
  differs.now.fill(1, b, bEnd);
};

/**
 * Myers' greedy search: after each edit it knows how far down `was` a path can be on every diagonal
 * (as many entries taken from `was` as from `now`, and `k` more). What it knew before each edit is
 * kept, to walk back from the end. When it takes too many edits or steps nothing is found, or with
 * `isPart` what the path has that came furthest. Answers what is left after that.
 */
const shortest = (
  work: Work,
  { a, aEnd, b, bEnd }: Box,
  edits: number,
  isPart = false,
): Box | undefined => {
  const { was, now, differs } = work;
  const [n, m] = [aEnd - a, bEnd - b];
  const most = Math.min(edits, n + m);
  const mid = most + 1;
  const far = new Int32Array(2 * mid + 1);
  const known: Int32Array[] = [];
  const isDown = (at: Int32Array, center: number, k: number, d: number): boolean =>
    k === -d || (k !== d && (at[center + k - 1] ?? 0) < (at[center + k + 1] ?? 0));
  const walkBack = (from: number, to: readonly [x: number, y: number]): Box => {
    let [x, y] = to;
    for (let left = from; left > 0; left -= 1) {
      const before = known[left - 1] ?? far;
      const down = isDown(before, left - 1, x - y, left);
      const k = x - y + (down ? 1 : -1);
      x = before[left - 1 + k] ?? 0;
      y = x - k;
      if (down) differs.now[b + y] = 1;
      else differs.was[a + x] = 1;
    }
    return { a: a + to[0], aEnd, b: b + to[1], bEnd };
  };
  for (let d = 0; d <= most && work.steps < MOST_STEPS; d += 1) {
    for (let k = -d; k <= d; k += 2) {
      const from = isDown(far, mid, k, d) ? (far[mid + k + 1] ?? 0) : (far[mid + k - 1] ?? 0) + 1;
      let x = from;
      while (x < n && x - k < m && was[a + x] === now[b + x - k]) x += 1;
      far[mid + k] = x;
      work.steps += x - from + 1;
      if (x >= n && x - k >= m) return walkBack(d, [n, m]);
    }
    known.push(far.slice(mid - d, mid + d + 1));
  }
  const last = known.length - 1;
  if (!isPart || last < 1) return undefined;
  let best: readonly [x: number, y: number] = [0, 0];
  for (let k = -last; k <= last; k += 2) {
    const x = known[last]?.[last + k] ?? 0;
    // One that has left the lists is no way through them.
    if (x <= n && x - k <= m && 2 * x - k > best[0] + best[1]) best = [x, x - k];
  }
  return best[0] + best[1] === 0 ? undefined : walkBack(last, best);
};

/** Where each entry stands that is there once; -1 for the others. */
const once = (all: List, from: number, to: number): ReadonlyMap<string | number, number> => {
  const found = new Map<string | number, number>();
  for (let at = from; at < to; at += 1) {
    const entry = all[at] ?? 0;
    found.set(entry, found.has(entry) ? -1 : at);
  }
  return found;
};

interface Anchor {
  readonly a: number;
  readonly b: number;
  readonly before: Anchor | undefined;
}

/** Entries that are there once on both sides, as many of them as are in the same order. */
const anchors = ({ was, now }: Work, { a, aEnd, b, bEnd }: Box): readonly Anchor[] => {
  const there = once(now, b, bEnd);
  /** The chain of each length whose last one is the furthest up in `now`. */
  const chains: Anchor[] = [];
  for (const [entry, at] of once(was, a, aEnd)) {
    const beside = there.get(entry) ?? -1;
    if (at < 0 || beside < 0) continue;
    let [low, high] = [0, chains.length];
    while (low < high) {
      const middle = (low + high) >> 1;
      if ((chains[middle]?.b ?? 0) < beside) low = middle + 1;
      else high = middle;
    }
    chains[low] = { a: at, b: beside, before: chains[low - 1] };
  }
  const all: Anchor[] = [];
  for (let one = chains.at(-1); one !== undefined; one = one.before) all.push(one);
  return all.reverse();
};

/** Where nothing holds the lists in place: as far as one gets, and on from there. */
const onwards = (work: Work, whole: Box): void => {
  const most = Math.min(MOST_STEPS, work.steps + MOST_ONWARDS);
  let left = whole;
  while (left.a < left.aEnd && left.b < left.bEnd && work.steps < most) {
    // Few at a time: twice as many are found in twice the time then, and not in four times that.
    const next = shortest(work, left, FEW_EDITS, true);
    if (next === undefined) break;
    left = next;
  }
  allOf(work, left);
};

const search = (work: Work, whole: Box): void => {
  const box = cut(work, whole);
  const isOneSided = box.a === box.aEnd || box.b === box.bEnd;
  if (!isOneSided && shortest(work, box, MOST_EDITS) !== undefined) return;
  const found = isOneSided || work.steps >= MOST_STEPS ? [] : anchors(work, box);
  if (found.length === 0) {
    onwards(work, box);
    return;
  }
  let { a, b } = box;
  for (const anchor of found) {
    search(work, { a, aEnd: anchor.a, b, bEnd: anchor.b });
    a = anchor.a + 1;
    b = anchor.b + 1;
  }
  search(work, { a, aEnd: box.aEnd, b, bEnd: box.bEnd });
};

/** A number for each entry of a box, those of `was` first: which are on one side only shows by it. */
const numbered = ({ was, now }: Work, { a, aEnd, b, bEnd }: Box) => {
  const known = new Map<string | number, number>();
  const [ofWas, ofNow] = [new Int32Array(aEnd - a), new Int32Array(bEnd - b)];
  const number = (entry: string | number): number => {
    const own = known.get(entry) ?? known.size;
    if (own === known.size) known.set(entry, own);
    return own;
  };
  for (let n = a; n < aEnd; n += 1) ofWas[n - a] = number(was[n] ?? 0);
  for (let n = b; n < bEnd; n += 1) ofNow[n - b] = number(now[n] ?? 0);
  return { ofWas, ofNow, kinds: known.size };
};

const kindsIn = (all: Int32Array, kinds: number): Uint8Array => {
  const isThere = new Uint8Array(kinds);
  for (let n = 0; n < all.length; n += 1) isThere[all[n] ?? 0] = 1;
  return isThere;
};

/** Those of a list that are on the other side too, and where each of them stood. */
const shared = (all: Int32Array, isOther: Uint8Array, from: number, differs: Uint8Array) => {
  const [entries, at] = [new Int32Array(all.length), new Int32Array(all.length)];
  let count = 0;
  for (let n = 0; n < all.length; n += 1) {
    const entry = all[n] ?? 0;
    if (isOther[entry] === 1) {
      entries[count] = entry;
      at[count] = from + n;
      count += 1;
    } else differs[from + n] = 1;
  }
  return { entries: entries.subarray(0, count), at };
};

const putBack = (found: Uint8Array, at: Int32Array, differs: Uint8Array): void => {
  for (let n = 0; n < found.length; n += 1) if (found[n] === 1) differs[at[n] ?? 0] = 1;
};

/** Almost all is another one. An entry that is nowhere on the other side needs no search. */
const searchLong = (work: Work, box: Box): void => {
  const { differs } = work;
  const { ofWas, ofNow, kinds } = numbered(work, box);
  const before = shared(ofWas, kindsIn(ofNow, kinds), box.a, differs.was);
  const after = shared(ofNow, kindsIn(ofWas, kinds), box.b, differs.now);
  const [was, now] = [before.entries, after.entries];
  const found = { was: new Uint8Array(was.length), now: new Uint8Array(now.length) };
  search(
    { was, now, differs: found, steps: 0 },
    { a: 0, aEnd: was.length, b: 0, bEnd: now.length },
  );
  putBack(found.was, before.at, differs.was);
  putBack(found.now, after.at, differs.now);
};

export const compare = (was: readonly string[], now: readonly string[]): Differs => {
  const differs = { was: new Uint8Array(was.length), now: new Uint8Array(now.length) };
  const work: Work = { was, now, differs, steps: 0 };
  const box = cut(work, { a: 0, aEnd: was.length, b: 0, bEnd: now.length });
  if (box.a === box.aEnd || box.b === box.bEnd) allOf(work, box);
  else if (shortest(work, box, FEW_EDITS) === undefined) searchLong(work, box);
  return differs;
};
