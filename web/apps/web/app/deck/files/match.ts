// Finds a file by a part of its name, as one types it: whole pieces of the name before letters picked
// out of it, the name before its folders, the last files before others that fit as well. The same
// letters always give the same order, and one more takes rows away without moving the rest.
//
// 50,000 names are looked at within a frame: nearly all fall out by the letters they lack, and only
// the best 50 are ever put in order.

/** The names under a folder, made ready once. */
export interface Index {
  readonly names: readonly string[];
  readonly low: readonly string[];
  /** Where the name of the file begins in each. */
  readonly begins: Uint32Array;
  /** The letters in the file's name, and in all of the path, a bit each. */
  readonly nameLetters: Uint32Array;
  readonly pathLetters: Uint32Array;
}

export interface Hit {
  readonly name: string;
  /** Letters of the file's name that were typed, each from and up to. */
  readonly marks: readonly (readonly [from: number, to: number])[];
}

export interface Asked {
  /** What to look for; the next one counts when there is nothing for the one before. */
  readonly texts: readonly string[];
  /** The first is all of a path, given from the root of the server on. */
  readonly isWhole?: true;
  readonly line?: number;
}

const MOST = 50;

const bitOf = (code: number): number => {
  if (code > 96 && code < 123) return 1 << (code - 97);
  if (code > 47 && code < 58) return 1 << 26;
  if (code === 46) return 1 << 27;
  if (code === 45) return 1 << 28;
  if (code === 95) return 1 << 29;
  return code === 47 ? 0 : 1 << 30;
};
const lettersOf = (low: string, from = 0): number => {
  let bits = 0;
  for (let at = from; at < low.length; at += 1) bits |= bitOf(low.charCodeAt(at));
  return bits >>> 0;
};

export const indexOf = (names: readonly string[]): Index => {
  const begins = new Uint32Array(names.length);
  const nameLetters = new Uint32Array(names.length);
  const pathLetters = new Uint32Array(names.length);
  const low = names.map((name, at) => {
    const small = name.toLowerCase();
    // One letter can become two, and then no place in it is right.
    const same = small.length === name.length ? small : name;
    const begin = name.lastIndexOf('/') + 1;
    begins[at] = begin;
    nameLetters[at] = lettersOf(same, begin);
    pathLetters[at] = lettersOf(same);
    return same;
  });
  return { names, low, begins, nameLetters, pathLetters };
};

/**
 * What was typed or pasted: `name:42`, a line of a compiler, a path from the root of the server or
 * from a folder above this one (`dir`).
 */
export const readAsked = (typed: string, dir: string): Asked => {
  const bare = typed.trim().replace(/^["'`(<[]+|["'`)>\],;]+$/g, '');
  const [, path = bare, line] = /^(.*?)(?::|\(|#L)(\d*)(?:[:,.-].*|\).*)?$/s.exec(bare) ?? [];
  const root = `${dir === '/' ? '' : dir}/`;
  const isWhole = path.startsWith(root);
  const text = isWhole ? path.slice(root.length) : path.replace(/^(?:\.\/)+/, '');
  const texts = [text];
  // Its first folders are the last ones of where we are.
  const parts = text.replace(/^~?\//, '').split('/');
  for (let count = parts.length - 1; count > 0; count -= 1) {
    if (!root.endsWith(`/${parts.slice(0, count).join('/')}/`)) continue;
    texts.push(parts.slice(count).join('/'));
    break;
  }
  // As git writes it.
  if (/^[ab]\/./.test(text)) texts.push(text.slice(2));
  // `name:` is on its way to a line, and `:42` has no name.
  return { texts, ...(isWhole && { isWhole }), ...(line && { line: Number(line) }) };
};

/** Letters that belong together; a capital wants the beginning of a word. */
interface Piece {
  readonly low: string;
  readonly capitals: readonly boolean[] | undefined;
}
/** `app/ses`: a file by the last, in folders by the others, in this order. */
interface Pattern {
  readonly folders: readonly (readonly Piece[])[];
  readonly name: readonly Piece[];
  readonly letters: number;
}

const piecesOf = (text: string): readonly Piece[] =>
  text
    .split(/[\s*]+/)
    .filter((each) => each !== '')
    .map((each) => {
      const low = each.toLowerCase();
      if (low.length !== each.length) return { low: each, capitals: undefined };
      const capitals = low === each ? undefined : [...each].map((letter, at) => letter !== low[at]);
      return { low, capitals };
    });

const patternOf = (text: string): Pattern => {
  const parts = text.split('/').map(piecesOf);
  return {
    folders: parts.slice(0, -1).filter((pieces) => pieces.length > 0),
    name: parts.at(-1) ?? [],
    letters: lettersOf(
      parts
        .flat()
        .map(({ low }) => low)
        .join(''),
    ),
  };
};

const isUpper = (code: number): boolean => code > 64 && code < 91;
const isDigit = (code: number): boolean => code > 47 && code < 58;
const isLetter = (code: number): boolean =>
  (code > 96 && code < 123) || isUpper(code) || isDigit(code) || code > 127;

/** A word begins here: after a sign, at a hump, at a number. `from` is where the name begins. */
const isStart = (text: string, at: number, from: number): boolean => {
  if (at === from) return true;
  const code = text.charCodeAt(at);
  const before = text.charCodeAt(at - 1);
  if (!isLetter(before)) return isLetter(code);
  if (isUpper(code)) {
    if (!isUpper(before)) return true;
    const next = text.charCodeAt(at + 1);
    return next > 96 && next < 123;
  }
  return isDigit(code) && !isDigit(before);
};

/** How well it fits, the less the better; steps of ten, so that within one there is some room. */
const EXACT = 0;
const STEM = 10;
const START = 20;
const WORD = 30;
/** Two pieces, each at the beginning of a word; more of them are close to being only letters. */
const HUMPS = 40;
const INSIDE = 50;
const MANY = 55;
const FOLDER = 70;
const LOOSE = 90;
const NONE = -1;

/** One folder or the name of the file, and what of it was typed. */
interface Field {
  text: string;
  low: string;
  from: number;
  to: number;
  marks: [number, number][] | undefined;
}
/** Filled anew for each path: to make one takes longer than to look at it. */
const file: Field = { text: '', low: '', from: 0, to: 0, marks: undefined };
const above: Field = { ...file };

const fits = ({ capitals }: Piece, at: number, { text, from }: Field, place: number): boolean =>
  capitals?.[at] !== true || isUpper(text.charCodeAt(place)) || isStart(text, place, from);

/** Two letters may lie between those that are picked out. */
const NEAR = 3;
/** Looks no further into a name that is made of the same letter over and over. */
const PATIENCE = 400;
let steps = 0;

/**
 * Pieces of it, each at the beginning of a word: `fiwi` is files-window. The longest pieces are
 * tried first; answers how many there are, 0 when it does not fit so. `gap`: a letter may also
 * follow the last one closely, in the middle of a word.
 */
const humps = (piece: Piece, done: number, field: Field, after: number, gap = 0): number => {
  const { low, text, from, to, marks } = field;
  const code = piece.low.charCodeAt(done);
  for (let at = after; at < to; at += 1) {
    if (low.charCodeAt(at) !== code || !fits(piece, done, field, at)) continue;
    if (!isStart(text, at, from) && (done === 0 || at - after > gap - 1)) continue;
    let run = 1;
    while (
      done + run < piece.low.length &&
      at + run < to &&
      low.charCodeAt(at + run) === piece.low.charCodeAt(done + run) &&
      fits(piece, done + run, field, at + run)
    ) {
      run += 1;
    }
    for (; run > 0; run -= 1) {
      steps += 1;
      if (steps > PATIENCE) return 0;
      const isAll = done + run === piece.low.length;
      const rest = isAll ? 0 : humps(piece, done + run, field, at + run, gap);
      if (!isAll && rest === 0) continue;
      marks?.push([at, at + run]);
      return rest + 1;
    }
  }
  return 0;
};

/** The place of a piece in one, at the beginning of a word where it can be, or the first; `NONE`. */
const wholeAt = (piece: Piece, field: Field, after: number, isFirst = false): number => {
  const { text, low, from, to } = field;
  let inside = NONE;
  let at = low.indexOf(piece.low, after);
  for (; at !== NONE && at + piece.low.length <= to; at = low.indexOf(piece.low, at + 1)) {
    const place = at;
    if (piece.capitals?.every((_, each) => fits(piece, each, field, place + each)) === false) {
      continue;
    }
    if (isFirst || isStart(text, at, from)) return at;
    if (inside === NONE) inside = at;
  }
  return inside;
};

const oneIn = (piece: Piece, field: Field): number => {
  const { low, text, from, to, marks } = field;
  const size = piece.low.length;
  const at = wholeAt(piece, field, from);
  if (at !== NONE) {
    if (at === from || isStart(text, at, from)) {
      marks?.push([at, at + size]);
      if (at !== from) return WORD;
      if (to - from === size) return EXACT;
      return low[from + size] === '.' ? STEM : START;
    }
  }
  steps = 0;
  const count = humps(piece, 0, field, from);
  const isFirst = low.charCodeAt(from) === piece.low.charCodeAt(0);
  if (count > 0) return (count > 2 ? MANY : HUMPS) + Math.min(9, count) + (isFirst ? 0 : 5);
  if (at === NONE) return NONE;
  marks?.push([at, at + size]);
  return INSIDE;
};

/** One after the other, with anything between them. */
const allIn = (pieces: readonly Piece[], field: Field, isFirst = false): number => {
  // By number, here and below: taking a list apart costs more than all else for 50,000 names.
  const first = pieces[0];
  if (first === undefined) return START;
  if (pieces.length === 1) return oneIn(first, field);
  let after = field.from;
  for (const piece of pieces) {
    const at = wholeAt(piece, field, after, isFirst);
    if (at === NONE) {
      if (isFirst) return NONE;
      // One at the beginning of a word may leave no room for the next: each as early as it can be.
      field.marks?.splice(0);
      return allIn(pieces, field, true);
    }
    field.marks?.push([at, at + piece.low.length]);
    after = at + piece.low.length;
  }
  return WORD + Math.min(9, pieces.length);
};

/** From the file upwards, each in the nearest folder it fits; how far that is from a plain path. */
const foldersIn = (
  folders: readonly (readonly Piece[])[],
  text: string,
  low: string,
  begin: number,
): number => {
  above.text = text;
  above.low = low;
  let far = 0;
  let to = begin - 1;
  for (let at = folders.length - 1; at >= 0; at -= 1) {
    for (;;) {
      if (to <= 0) return NONE;
      above.from = low.lastIndexOf('/', to - 1) + 1;
      above.to = to;
      const fit = allIn(folders[at] ?? [], above);
      to = above.from - 1;
      if (fit !== NONE) {
        far += fit === EXACT ? 0 : fit <= START ? 1 : 2;
        break;
      }
      far += 1;
    }
  }
  return Math.min(9, far);
};

type Fit = (
  pattern: Pattern,
  index: Index,
  which: number,
  marks?: [number, number][] | undefined,
) => number;

const aim = (index: Index, which: number, marks: Field['marks']): void => {
  file.text = index.names[which] ?? '';
  file.low = index.low[which] ?? '';
  file.from = index.begins[which] ?? 0;
  file.to = file.text.length;
  file.marks = marks;
};

/** In the name of the file, and in folders where some were typed; or `NONE`. */
const inName: Fit = ({ folders, name, letters }, index, which, marks) => {
  const wanted = folders.length > 0 ? index.pathLetters : index.nameLetters;
  if ((letters & ~(wanted[which] ?? 0)) !== 0) return NONE;
  aim(index, which, marks);
  const fit = allIn(name, file);
  if (fit === NONE || folders.length === 0) return fit;
  const far = foldersIn(folders, file.text, file.low, file.from);
  return far === NONE ? NONE : Math.min(FOLDER - 1, fit + far);
};

/** So many letters it takes: fewer are in nearly every path. */
const canBeElsewhere = ({ folders, name }: Pattern): boolean =>
  folders.length === 0 && (name.length > 1 || (name[0]?.low.length ?? 0) > 2);

/** For when no name fits: the folder, or letters of the name that are close to each other. */
const elsewhere: Fit = ({ name, letters }, index, which, marks) => {
  if ((letters & ~(index.pathLetters[which] ?? 0)) !== 0) return NONE;
  aim(index, which, marks);
  const { text, low, from } = file;
  // Words for the folder and the file: `deck tree` is deck/files/tree.tsx.
  for (let cut = name.length - 1; cut > 0; cut -= 1) {
    if (marks !== undefined) marks.length = 0;
    if (allIn(name.slice(cut), file) === NONE) continue;
    const dirs = name.slice(0, cut).map((piece) => [piece]);
    const far = foldersIn(dirs, text, low, from);
    if (far !== NONE) return FOLDER + far;
  }
  const piece = name[0];
  if (name.length !== 1 || piece === undefined) return NONE;
  above.text = text;
  above.low = low;
  above.from = 0;
  above.to = from;
  const at = wholeAt(piece, above, 0);
  if (at !== NONE && isStart(text, at, 0)) return FOLDER + 10;
  // `flwndw`
  steps = 0;
  const count = humps(piece, 0, file, from, NEAR);
  return count === 0 ? NONE : LOOSE + Math.min(9, count);
};

export type Find = (asked: Asked, recent: readonly string[]) => readonly Hit[];

/** What is left of the names, and which are the best of them. */
interface Left {
  readonly all: readonly number[];
  readonly best: readonly number[];
}

/**
 * Remembers what the last letters left over: with one more only that has to be looked at. `isGone`:
 * a name that is in the index and no longer on the server.
 */
export const finder = (index: Index, isGone = (_name: string): boolean => false): Find => {
  const { names } = index;
  const scan = (
    fit: Fit,
    pattern: Pattern,
    from: readonly number[] | undefined,
    recent: ReadonlyMap<string, number>,
  ): Left => {
    const all: number[] = [];
    /** Sorted, the best first: how well it fits, how lately it was seen, how short it is. */
    const best: number[] = [];
    const count = from?.length ?? names.length;
    for (let at = 0; at < count; at += 1) {
      const which = from?.[at] ?? at;
      const how = fit(pattern, index, which);
      if (how === NONE) continue;
      all.push(which);
      const name = names[which] ?? '';
      const seen = recent.size === 0 ? 63 : Math.min(63, recent.get(name) ?? 63);
      const key = ((how * 64 + seen) * 4096 + Math.min(4095, name.length)) * 65_536 + which;
      if (best.length === MOST && key > (best[MOST - 1] ?? 0)) continue;
      if (isGone(name)) continue;
      let place = best.length;
      while (place > 0 && (best[place - 1] ?? 0) > key) place -= 1;
      best.splice(place, 0, key);
      if (best.length > MOST) best.pop();
    }
    return { all, best: best.map((key) => key % 65_536) };
  };

  let last: { readonly text: string; readonly named: Left; readonly others: Left | undefined } = {
    ...{ text: '', named: { all: [], best: [] }, others: undefined },
  };
  const look = (text: string, recent: ReadonlyMap<string, number>) => {
    const pattern = patternOf(text);
    if (pattern.name.length === 0 && pattern.folders.length === 0) return undefined;
    // What goes on in the middle of a word takes only away.
    const isMore =
      last.text !== '' &&
      text.startsWith(last.text) &&
      !/[\s*/]/.test(text.slice(last.text.length - 1));
    const named = scan(inName, pattern, isMore ? last.named.all : undefined, recent);
    const isNamed = named.best.length > 0;
    const others =
      isNamed || !canBeElsewhere(pattern)
        ? undefined
        : scan(elsewhere, pattern, isMore ? last.others?.all : undefined, recent);
    last = { text, named, others };
    return { pattern, fit: isNamed ? inName : elsewhere, best: (others ?? named).best };
  };

  return ({ texts, isWhole }, seen) => {
    const recent = new Map(seen.map((name, at) => [name, at + 1]));
    if (isWhole) recent.set(texts[0] ?? '', 0);
    for (const text of texts) {
      const found = look(text, recent);
      if (found === undefined || found.best.length === 0) continue;
      return found.best.map((which) => {
        const marks: [number, number][] = [];
        found.fit(found.pattern, index, which, marks);
        const begin = index.begins[which] ?? 0;
        return {
          name: names[which] ?? '',
          marks: marks
            .toSorted(([a], [b]) => a - b)
            .map(([from, to]) => [from - begin, to - begin] as const),
        };
      });
    }
    return [];
  };
};
