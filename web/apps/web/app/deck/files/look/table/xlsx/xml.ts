// XML from its first letter to its last, once, and nothing of it is kept: a sheet has a hundred
// megabytes of it, and as a tree in memory ten times that. What the parts of an Office file may not
// have (ECMA-376 part 2, 8.1.4) is refused: a DOCTYPE, which could declare words that stand for others.
// https://www.w3.org/TR/xml/
import { because } from '../../errors';
import type { Still } from '../../still';
import { Turns } from './turns';

const [BLANK, BANG, TWICE, ONCE, SLASH] = [32, 33, 34, 39, 47];
const [COLON, OPEN, EQUALS, CLOSE, QUESTION] = [58, 60, 61, 62, 63];

/** What is no element, from its first signs to its last. */
const OTHERS = [
  ['<!--', '-->'],
  ['<![CDATA[', ']]>'],
  ['<?', '?>'],
] as const;

/** No program lets a cell have more. */
export const MOST_LETTERS = 32_767;
/** Each can be written as `_x000D_`. What stands behind so many signs is behind the last letter. */
export const MOST_SIGNS = 7 * (MOST_LETTERS + 1);
/** And each of these as `&#x0010ffff;`. */
const MOST_WRITTEN = 12 * MOST_SIGNS;
/** Attributes of one element, or remarks in one text: some hundred times what a program writes. */
const MOST_ON_ONE = 10_000;
/** Elements in each other: some fifty times what a program writes. */
const MOST_DEEP = 1000;
/** After so many letters the clock is looked at: a millisecond or two. */
const STEP = 64 * 1024;

const KNOWN: Readonly<Record<string, string>> = {
  lt: '<',
  gt: '>',
  amp: '&',
  quot: '"',
  apos: "'",
};

const signOf = (code: number): string => (code > 0x10ffff ? '\ufffd' : String.fromCodePoint(code));

const plain = (text: string): string =>
  text.includes('&')
    ? text.replace(
        /&(?:#(\d{1,8})|#x([\da-fA-F]{1,8})|([a-z]{2,4}));/g,
        (all, ten?: string, sixteen?: string, word = '') => {
          if (ten !== undefined) return signOf(Number(ten));
          if (sixteen !== undefined) return signOf(Number.parseInt(sixteen, 16));
          return KNOWN[word] ?? all;
        },
      )
    : text;

/** UTF-8, or what its first two bytes say. */
export const textOf = (bytes: Uint8Array): string => {
  const start = `${bytes[0]} ${bytes[1]}`;
  const label = { '255 254': 'utf-16le', '254 255': 'utf-16be' }[start] ?? 'utf-8';
  return new TextDecoder(label).decode(bytes);
};

class Xml {
  /** Of the element that begins or ends here, without what stands before its colon. */
  name = '';
  /** Where the last one stands that has begun. */
  start = 0;
  #at = 0;
  /** So many are open. */
  #deep = 0;
  /** Of each of these its `name`, and where all of it begins and ends: to compare letters is cheap. */
  readonly #names: string[] = [];
  readonly #starts = new Uint32Array(MOST_DEEP);
  readonly #stops = new Uint32Array(MOST_DEEP);
  #isEmpty = false;
  #isBegun = false;
  /** Of each attribute where its name begins and ends, and its value; those of the last element. */
  readonly #places: number[] = [];
  #said = 0;

  constructor(private readonly text: string) {}

  /** So many letters are read. */
  get at(): number {
    return this.#at;
  }

  /** On to where the next element begins or ends. One without an end of its own has one here. */
  next(): 'begins' | 'ends' | 'remark' | 'over' {
    if (this.#isEmpty) return this.#ends();
    const at = this.#nextTag();
    if (at < 0) {
      if (!this.#isBegun || this.#deep > 0) throw because('broken');
      return 'over';
    }
    const sign = this.text.charCodeAt(at + 1);
    if (sign === BANG || sign === QUESTION) {
      this.#at = this.#afterOther(at);
      return 'remark';
    }
    if (sign !== SLASH) return this.#begins(at + 1);
    const end = this.#afterBlanks(this.#afterSame(at + 2));
    if (this.text.charCodeAt(end) !== CLOSE) throw because('broken');
    this.#at = end + 1;
    return this.#ends();
  }

  /** What stands in the element that begins here, up to the next one; or behind the one that ends. */
  words(): string {
    if (this.#isEmpty) return '';
    let words = '';
    for (let remarks = 0; remarks < MOST_ON_ONE; remarks += 1) {
      const at = this.#nextTag();
      if (at < 0) throw because('broken');
      if (at > this.#at) words += this.#plain(this.#at, at);
      this.#at = at;
      const sign = this.text.charCodeAt(at + 1);
      if (sign !== BANG && sign !== QUESTION) return words;
      this.#at = this.#afterOther(at);
      if (this.text.startsWith('<![CDATA[', at)) words += this.text.slice(at + 9, this.#at - 3);
    }
    throw because('tooLong');
  }

  /** An attribute of the element that begins here. `:id` is one of another namespace, whatever that is called. */
  said(name: string): string | undefined {
    const isOther = name.startsWith(':');
    for (let nth = 0; nth < this.#said; nth += 4) {
      const to = this.#places[nth + 1] ?? 0;
      const long = to - (this.#places[nth] ?? 0);
      if (isOther ? long <= name.length : long !== name.length) continue;
      if (!this.text.startsWith(name, to - name.length)) continue;
      return this.#plain(this.#places[nth + 2] ?? 0, this.#places[nth + 3] ?? 0);
    }
    return undefined;
  }

  #plain(from: number, to: number): string {
    return plain(this.text.slice(from, Math.min(to, from + MOST_WRITTEN)));
  }

  #ends(): 'ends' {
    this.#isEmpty = false;
    this.#deep -= 1;
    this.name = this.#names[this.#deep] ?? '';
    return 'ends';
  }

  #begins(from: number): 'begins' {
    const { text } = this;
    if (this.#deep === MOST_DEEP) throw because('tooLong');
    this.start = from - 1;
    let at = this.#afterName(from, true);
    this.#names[this.#deep] = this.name;
    this.#starts[this.#deep] = from;
    this.#stops[this.#deep] = at;
    this.#deep += 1;
    this.#said = 0;
    for (;;) {
      at = this.#afterBlanks(at);
      const sign = text.charCodeAt(at);
      if (sign === CLOSE) break;
      if (sign === SLASH && text.charCodeAt(at + 1) === CLOSE) {
        this.#isEmpty = true;
        at += 1;
        break;
      }
      const end = this.#afterName(at);
      const equals = this.#afterBlanks(end);
      if (text.charCodeAt(equals) !== EQUALS) throw because('broken');
      const quote = this.#afterBlanks(equals + 1);
      const mark = text.charCodeAt(quote);
      if (mark !== TWICE && mark !== ONCE) throw because('broken');
      const last = text.indexOf(mark === TWICE ? '"' : "'", quote + 1);
      if (last < 0) throw because('broken');
      if (this.#said === 4 * MOST_ON_ONE) throw because('tooLong');
      this.#places[this.#said] = at;
      this.#places[this.#said + 1] = end;
      this.#places[this.#said + 2] = quote + 1;
      this.#places[this.#said + 3] = last;
      this.#said += 4;
      at = last + 1;
    }
    this.#at = at + 1;
    this.#isBegun = true;
    return 'begins';
  }

  /** Most often it stands right here. */
  #nextTag(): number {
    const at = this.#at;
    return this.text.charCodeAt(at) === OPEN ? at : this.text.indexOf('<', at);
  }

  /** Of an element it is kept. */
  #afterName(from: number, isElement = false): number {
    let at = from;
    let start = from;
    for (let sign = this.text.charCodeAt(at); sign > BLANK; sign = this.text.charCodeAt(at)) {
      if (sign === CLOSE || sign === SLASH || sign === EQUALS) break;
      at += 1;
      if (sign === COLON) start = at;
    }
    if (at === from) throw because('broken');
    if (isElement) this.name = this.text.slice(start, at);
    return at;
  }

  /** An element ends by the name it began with, letter for letter. */
  #afterSame(from: number): number {
    if (this.#deep === 0) throw because('broken');
    const stop = this.#stops[this.#deep - 1] ?? 0;
    let at = from;
    for (let as = this.#starts[this.#deep - 1] ?? 0; as < stop; as += 1, at += 1) {
      if (this.text.charCodeAt(as) !== this.text.charCodeAt(at)) throw because('broken');
    }
    return at;
  }

  #afterBlanks(from: number): number {
    let at = from;
    while (this.text.charCodeAt(at) <= BLANK) at += 1;
    return at;
  }

  #afterOther(at: number): number {
    const other = OTHERS.find(([start]) => this.text.startsWith(start, at));
    const last = other === undefined ? -1 : this.text.indexOf(other[1], at + other[0].length);
    if (other === undefined || last < 0) throw because('broken');
    return last + other[1].length;
  }
}

/** What is asked of an element where it begins. */
export type Tag = Pick<Xml, 'name' | 'start' | 'words' | 'said'>;
/** And where it ends. */
export type End = Pick<Xml, 'name' | 'at' | 'words'>;

/** Each element of it in turn: where it begins, and where it ends. */
export const readXml = async (
  part: string,
  still: Still,
  begins: (tag: Tag) => void,
  ends: (tag: End) => void = () => undefined,
): Promise<void> => {
  const xml = new Xml(part);
  const turns = new Turns(still);
  const goOn = (): boolean => {
    for (const end = xml.at + STEP; xml.at < end; ) {
      const what = xml.next();
      if (what === 'over') return false;
      if (what === 'begins') begins(xml);
      else if (what === 'ends') ends(xml);
    }
    return true;
  };
  while (goOn()) if (turns.isDue) await turns.take();
};
