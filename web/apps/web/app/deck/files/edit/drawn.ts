// The lines of a part on the page. Nothing is taken off it while somebody types: Chrome ends what one
// undo takes back wherever a node goes, be it in another part of the page, and an undo would bring
// back letter after letter. So what is there gets other words, and what is too much gets none.
import type { Paint } from '../languages';
import type { PaintedLine } from '../paint';
import { wordsOf } from '../pieces';

/** A piece in a colour, and what follows it up to the next one. */
interface Unit {
  readonly paint: Paint | undefined;
  readonly words: string;
  readonly after: string;
}

interface Node {
  readonly piece: HTMLElement;
  readonly words: Text;
  readonly after: Text;
  unit: Unit;
}

const NOTHING: Unit = { paint: undefined, words: '', after: '' };

const isSame = (one: Unit | undefined, other: Unit | undefined): boolean =>
  one?.paint === other?.paint && one?.words === other?.words && one?.after === other?.after;

/** What stands before the first colour, and the rest. */
const unitsOf = (
  lines: readonly PaintedLine[],
  end: string,
): { readonly first: string; readonly units: readonly Unit[] } => {
  let first = '';
  const units: { paint: Paint; words: string; after: string }[] = [];
  const add = (words: string): void => {
    const last = units.at(-1);
    if (last === undefined) first += words;
    else last.after += words;
  };
  for (const [n, line] of lines.entries()) {
    if (n > 0) add('\n');
    for (const [paint, words] of line) {
      if (paint === undefined) add(words);
      else units.push({ paint, words, after: '' });
    }
  }
  add(end);
  return { first, units };
};

export interface Drawing {
  readonly lines: readonly PaintedLine[];
  readonly end: string;
  /** A large file has more words in a colour than a page can take: only what is in sight has them. */
  readonly isColoured: boolean;
}

/** `classes`: what a colour is called in the stylesheet. */
export const createDrawn = (
  within: HTMLElement,
  classes: Readonly<Record<string, string | undefined>>,
): ((drawing: Drawing) => void) => {
  const first = document.createTextNode('');
  within.append(first);
  let nodes: readonly Node[] = [];
  const make = (before: Node | undefined): Node => {
    const piece = document.createElement('span');
    const [words, after] = [document.createTextNode(''), document.createTextNode('')];
    piece.append(words);
    within.insertBefore(piece, before?.piece ?? null);
    within.insertBefore(after, before?.piece ?? null);
    return { piece, words, after, unit: NOTHING };
  };
  const fill = (node: Node, unit: Unit): void => {
    const { paint, words, after } = node.unit;
    if (unit.paint !== paint) {
      node.piece.className = (unit.paint === undefined ? undefined : classes[unit.paint]) ?? '';
    }
    if (unit.words !== words) node.words.data = unit.words;
    if (unit.after !== after) node.after.data = unit.after;
    node.unit = unit;
  };
  return ({ lines, end, isColoured }) => {
    const next = isColoured
      ? unitsOf(lines, end)
      : { first: lines.map(wordsOf).join('\n') + end, units: [] };
    if (first.data !== next.first) first.data = next.first;
    const { units } = next;
    const most = Math.min(nodes.length, units.length);
    let above = 0;
    while (above < most && isSame(nodes[above]?.unit, units[above])) above += 1;
    let below = 0;
    while (below < most - above && isSame(nodes.at(-1 - below)?.unit, units.at(-1 - below))) {
      below += 1;
    }
    const kept = nodes.slice(nodes.length - below);
    const free = nodes.slice(above, nodes.length - below);
    const middle = units.slice(above, units.length - below);
    const more = Array.from({ length: Math.max(0, middle.length - free.length) }, () =>
      make(kept[0]),
    );
    const own = [...free, ...more];
    for (const [n, node] of own.entries()) fill(node, middle[n] ?? NOTHING);
    nodes = [...nodes.slice(0, above), ...own, ...kept];
  };
};
