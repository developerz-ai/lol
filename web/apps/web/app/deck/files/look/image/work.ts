// How much there is to draw in a drawing, counted before the browser gets it. A shape in it can be
// drawn once more by its name, and so can those that do: a few lines are a billion shapes then. They
// are made on the thread of the page, and nothing stops that but closing the tab.
import { dataType, isPictureType } from '../data';
import { countOf, isDeeper } from '../scan';
import { drawingIn } from './inside';
import { HIDDEN, named, namesIn, type Paint, type Said, saidIn } from './paints';

/** One is a shape drawn once, some 8 µs on a fast machine: all of it is about two seconds. */
export const MOST_WORK = 200_000;
/** A copy costs more than what it is of: it is made as elements of its own. */
const COPY = 5;
/** What is drawn aside, as large as the drawing, and then laid on it. */
const [CLIP, MASK] = [40, 250];
const [BLUR, EFFECT] = [200, 50];
const HEAVY = /^fe(?:GaussianBlur|DropShadow|Morphology|Turbulence|ConvolveMatrix|.+Lighting)$/;
/** An effect reaches a tenth beyond its shape on each side, or as far as it says; a browser cuts it. */
const [REACH, FARTHEST] = ['120%', 40];
/** So many letters are as much as a shape: of words, and of what else is written in an element. */
const [WORDS, LETTERS] = [20, 300];
const NO_WORDS = /^(?:style|script|metadata)$/;
/** Of elements in each other and names that lead to names, and of drawings in drawings. */
const [DEEPEST, MOST_INSIDE] = [200, 3];
/** What one of these names is drawn in its place. */
const COPIES = /^(?:use|feImage|pattern|filter)$/;
const LEADS = /^(?:(?:xlink:)?href|src|poster|data)$/;

interface Weight {
  /** Elements that are drawn where they stand. */
  readonly own: number;
  readonly copied: number;
  readonly more: number;
  /** Of its lines: a mark can stand on each. */
  readonly corners: number;
}
const ENDLESS: Weight = { own: 0, copied: Infinity, more: 0, corners: 0 };

const sum = ({ own, copied, more }: Weight): number => own + COPY * copied + more;
/** None of something without an end is none. */
const times = (count: number, work: number): number => (count === 0 ? 0 : count * work);

/** An element and its end: reading a million of them is what takes the time. */
const MOST_TAGS = 2 * MOST_WORK;

/** Of one element each with each: a browser looks through those before it to hand one out. */
const MOST_NAMES = 1e8;

class Count {
  readonly #weights = new Map<Element, Weight>();
  readonly #effects = new Map<Element, number>();
  readonly #drawings = new Map<string, number>();
  readonly #page: Document;
  /** In its own measure, 0 where it does not say it. */
  readonly #size: { readonly width: number; readonly height: number };
  readonly #said: Said;
  /** So many drawings hold this one. */
  readonly #inside: number;

  constructor(page: Document, said: Said, inside: number) {
    this.#page = page;
    const root = page.documentElement;
    const box =
      root
        .getAttribute('viewBox')
        ?.slice(0, 200)
        .trim()
        .split(/[\s,]+/) ?? [];
    const sizeOf = (side: string, said: string | undefined): number =>
      Number.parseFloat(said ?? root.getAttribute(side) ?? '') || 0;
    this.#size = { width: sizeOf('width', box[2]), height: sizeOf('height', box[3]) };
    this.#said = said;
    this.#inside = inside;
  }

  weigh(el: Element, deep: number): Weight {
    const known = this.#weights.get(el);
    if (known !== undefined) return known;
    if (deep > DEEPEST) return ENDLESS;
    // Until it is known: what leads back to itself has no end.
    this.#weights.set(el, ENDLESS);
    const parts: Weight[] = [{ own: 1, copied: 0, more: 0, corners: 0 }];
    const extra = (more: number, corners = 0) => parts.push({ own: 0, copied: 0, more, corners });
    const paints = [...this.#said.of(el)];
    for (const { name, value } of el.attributes) {
      extra(value.length / LETTERS, this.#corners(name, value));
      if (LEADS.test(name)) paints.push(['href', value]);
      else paints.push(...this.#said.here(el, name, value));
      // Several, and one of them is taken.
      if (name === 'srcset' && /data:/i.test(value.replace(/\s+/g, ''))) return ENDLESS;
    }
    for (const child of el.childNodes) {
      if (child.nodeType === 1) parts.push(this.weigh(child as Element, deep + 1));
      else extra((child.nodeValue?.length ?? 0) / (NO_WORDS.test(el.localName) ? LETTERS : WORDS));
    }
    for (const [name, value] of paints) {
      if (name !== 'href') continue;
      extra(this.#inPlace(value));
      const other = COPIES.test(el.localName) ? named(this.#page, value) : null;
      if (other === null) continue;
      const { own, copied, more, corners } = this.weigh(other, deep + 1);
      parts.push({ own: 0, copied: own + copied, more, corners });
    }
    const all = parts.reduce((one, other) => ({
      own: one.own + other.own,
      copied: one.copied + other.copied,
      more: one.more + other.more,
      corners: one.corners + other.corners,
    }));
    const painted = paints.reduce((work, paint) => work + this.#paint(paint, all, deep + 1), 0);
    const weight = { ...all, more: all.more + painted };
    this.#weights.set(el, weight);
    return weight;
  }

  #corners(name: string, value: string): number {
    if (name !== 'd' && name !== 'points') return 0;
    // Rather more than there are: `1.5` has two.
    let [numbers, wasDigit] = [0, false];
    for (let at = 0; at < value.length; at += 1) {
      const code = value.charCodeAt(at);
      const isDigit = code >= 48 && code <= 57;
      if (isDigit && !wasDigit) numbers += 1;
      wasDigit = isDigit;
    }
    return numbers;
  }

  /** What an address takes that is itself a file. */
  #inPlace(address: string): number {
    const type = dataType(address);
    if (type === undefined || isPictureType(type)) return 0;
    if (type !== 'image/svg+xml') return Infinity;
    const known = this.#drawings.get(address) ?? countIn(drawingIn(address), this.#inside + 1);
    this.#drawings.set(address, known);
    return known;
  }

  /** What it takes to paint what is in `all` with it. */
  #paint([name, value]: Paint, all: Weight, deep: number): number {
    if (name === 'href') return 0;
    if (name === HIDDEN[0]) return Infinity;
    // `blur(2px)`, without a name.
    let work = name === 'filter' ? BLUR * (value.match(/(?:blur|shadow)\(/g)?.length ?? 0) : 0;
    for (const id of namesIn(value)) {
      const other = named(this.#page, id);
      if (other === null || other.localName.endsWith('Gradient')) continue;
      if (name === 'filter') work += this.#effect(other, deep);
      else {
        const once = sum(this.weigh(other, deep));
        if (name === 'clip-path') work += CLIP + once;
        else if (name.includes('mask')) work += MASK + once;
        // The others are handed down to everything in it.
        else work += times(name === 'marker-mid' ? all.corners : all.own + all.copied, once);
      }
    }
    return work;
  }

  #effect(filter: Element, deep: number): number {
    const known = this.#effects.get(filter);
    if (known !== undefined) return known;
    let work = sum(this.weigh(filter, deep));
    for (const step of filter.querySelectorAll('*')) {
      const radius = Number.parseFloat(step.getAttribute('radius') ?? '') || 0;
      work += (HEAVY.test(step.localName) ? BLUR : EFFECT) * Math.max(1, radius / 5);
    }
    // In shares of its shape, or in the measure of the drawing.
    const isInAll = filter.getAttribute('filterUnits') === 'userSpaceOnUse';
    const share = (side: 'width' | 'height'): number => {
      const reach = filter.getAttribute(side) ?? REACH;
      const size = Number.parseFloat(reach) || 0;
      if (reach.trim().endsWith('%')) return size / 100;
      return isInAll ? size / (this.#size[side] || 1) : size;
    };
    const area = share('width') * share('height');
    work *= Math.min(FARTHEST, Math.max(1, area / 1.44));
    this.#effects.set(filter, work);
    return work;
  }
}

const countIn = (drawing: string | undefined, inside: number): number => {
  if (drawing === undefined) return Infinity;
  if (drawing === '') return 0;
  if (inside > MOST_INSIDE || countOf(drawing, '<', MOST_TAGS) === MOST_TAGS) return Infinity;
  if (isDeeper(drawing, DEEPEST)) return Infinity;
  const page = new DOMParser().parseFromString(drawing, 'image/svg+xml');
  // `<?xml-stylesheet href="data:…"?>`
  for (const { nodeType, nodeValue } of page.childNodes) {
    if (nodeType === 7 && /data:|&/i.test(nodeValue?.replace(/\s+/g, '') ?? '')) return Infinity;
  }
  const all = [...page.querySelectorAll('*')];
  if (all.reduce((sum, el) => sum + el.attributes.length ** 2, 0) > MOST_NAMES) return Infinity;
  const said = saidIn(page, all);
  if (said === undefined) return Infinity;
  const work = sum(new Count(page, said, inside).weigh(page.documentElement, 0));
  // Each rule is held against each element, most of them only by their first letters.
  return work + said.held / 1000;
};

/** More than any number where there is no end to it, or where nobody can tell. */
export const workIn = (drawing: string): number => {
  const work = countIn(drawing, 0);
  return Number.isNaN(work) ? Infinity : work;
};
