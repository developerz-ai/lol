// XML from its first letter to its last, once, and nothing of it is kept: a sheet has a hundred
// megabytes of it, and as a tree in memory ten times that. What the parts of an Office file may not
// have (ECMA-376 part 2, 8.1.4) is refused: a DOCTYPE, which could declare words that stand for others.
// https://www.w3.org/TR/xml/
import { because } from '../../errors';
import type { Still } from '../../still';

const [BLANK, BANG, TWICE, ONCE, SLASH] = [32, 33, 34, 39, 47];
const [COLON, OPEN, EQUALS, CLOSE, QUESTION] = [58, 60, 61, 62, 63];

/** What is no element, from its first signs to its last. */
const OTHERS = [
  ['<!--', '-->'],
  ['<![CDATA[', ']]>'],
  ['<?', '?>'],
] as const;

/** After so many elements, some 50 ms at most, the page gets its turn. */
const BREATH = 100_000;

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
  #at = 0;
  /** So many are open. */
  #deep = 0;
  #isEmpty = false;
  #isBegun = false;
  /** Of each attribute where its name begins and ends, and its value; those of the last element. */
  readonly #places: number[] = [];
  #said = 0;

  constructor(private readonly text: string) {}

  /** On to where the next element begins or ends. One without an end of its own has one here. */
  next(): 'begins' | 'ends' | 'over' {
    if (this.#isEmpty) return this.#ends();
    for (;;) {
      const at = this.#nextTag();
      if (at < 0) {
        if (!this.#isBegun || this.#deep > 0) throw because('broken');
        return 'over';
      }
      const sign = this.text.charCodeAt(at + 1);
      if (sign === BANG || sign === QUESTION) this.#at = this.#afterOther(at);
      else if (sign === SLASH) {
        const end = this.#afterBlanks(this.#afterName(at + 2, true));
        if (this.text.charCodeAt(end) !== CLOSE) throw because('broken');
        this.#at = end + 1;
        return this.#ends();
      } else return this.#begins(at + 1);
    }
  }

  /** What stands in the element that begins here, up to the next one. */
  words(): string {
    if (this.#isEmpty) return '';
    let words = '';
    for (;;) {
      const at = this.#nextTag();
      if (at < 0) throw because('broken');
      if (at > this.#at) words += plain(this.text.slice(this.#at, at));
      this.#at = at;
      const sign = this.text.charCodeAt(at + 1);
      if (sign !== BANG && sign !== QUESTION) return words;
      this.#at = this.#afterOther(at);
      if (this.text.startsWith('<![CDATA[', at)) words += this.text.slice(at + 9, this.#at - 3);
    }
  }

  /** An attribute of the element that begins here. `:id` is one of another namespace, whatever that is called. */
  said(name: string): string | undefined {
    const isOther = name.startsWith(':');
    for (let nth = 0; nth < this.#said; nth += 4) {
      const to = this.#places[nth + 1] ?? 0;
      const long = to - (this.#places[nth] ?? 0);
      if (isOther ? long <= name.length : long !== name.length) continue;
      if (!this.text.startsWith(name, to - name.length)) continue;
      return plain(this.text.slice(this.#places[nth + 2], this.#places[nth + 3]));
    }
    return undefined;
  }

  #ends(): 'ends' {
    this.#isEmpty = false;
    this.#deep -= 1;
    if (this.#deep < 0) throw because('broken');
    return 'ends';
  }

  #begins(from: number): 'begins' {
    const { text } = this;
    let at = this.#afterName(from, true);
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
      this.#places[this.#said] = at;
      this.#places[this.#said + 1] = end;
      this.#places[this.#said + 2] = quote + 1;
      this.#places[this.#said + 3] = last;
      this.#said += 4;
      at = last + 1;
    }
    this.#at = at + 1;
    this.#deep += 1;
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
export type Tag = Pick<Xml, 'name' | 'words' | 'said'>;

/** Each element of it in turn: where it begins, and where it ends. */
export const readXml = async (
  part: string,
  still: Still,
  begins: (tag: Tag) => void,
  ends: (tag: Pick<Tag, 'name'>) => void = () => undefined,
): Promise<void> => {
  const xml = new Xml(part);
  const goOn = (): boolean => {
    for (let left = BREATH; left > 0; left -= 1) {
      const what = xml.next();
      if (what === 'over') return false;
      if (what === 'begins') begins(xml);
      else ends(xml);
    }
    return true;
  };
  while (goOn()) await still(new Promise((go) => setTimeout(go)));
};
