// The writing systems a font is asked for, and what is shown of each: all of its letters, and a
// sentence, where one with many of them is known. One that is not here is shown by its signs.

export interface Script {
  /** ISO 15924: the browser knows what it is called in the reader's language. */
  readonly code: string;
  /** In lines. */
  readonly letters: readonly string[];
  readonly sentence?: string;
}

/** The letters between these two; what is no letter among them is left out. */
const between = (first: number, last: number): string =>
  Array.from({ length: last - first + 1 }, (_, nth) => String.fromCodePoint(first + nth))
    .filter((sign) => /\p{L}/u.test(sign))
    .join('');

const script = (
  code: string,
  letters: string | readonly (readonly [first: number, last: number])[],
  sentence?: string,
): Script => ({
  code,
  letters: typeof letters === 'string' ? [letters] : letters.map((run) => between(...run)),
  ...(sentence === undefined ? {} : { sentence }),
});

export const SCRIPTS: readonly Script[] = [
  script(
    'Latn',
    [
      [0x41, 0x5a],
      [0x61, 0x7a],
    ],
    'The quick brown fox jumps over the lazy dog',
  ),
  script(
    'Grek',
    [
      [0x391, 0x3a9],
      [0x3b1, 0x3c9],
    ],
    'Ξεσκεπάζω την ψυχοφθόρα βδελυγμία',
  ),
  script(
    'Cyrl',
    [
      [0x410, 0x42f],
      [0x430, 0x44f],
    ],
    'Съешь же ещё этих мягких французских булок, да выпей чаю',
  ),
  script('Armn', [
    [0x531, 0x556],
    [0x561, 0x586],
  ]),
  script('Geor', [[0x10d0, 0x10f0]]),
  script('Hebr', [[0x5d0, 0x5ea]], 'דג סקרן שט בים מאוכזב ולפתע מצא חברה'),
  script(
    'Arab',
    [[0x621, 0x64a]],
    'نص حكيم له سر قاطع وذو شأن عظيم مكتوب على ثوب أخضر ومغلف بجلد أزرق',
  ),
  script('Deva', [[0x905, 0x939]], 'ऋषियों को सताने वाले दुष्ट राक्षसों के राजा रावण'),
  script('Beng', [[0x985, 0x9b9]]),
  script('Guru', [[0xa05, 0xa39]]),
  script('Gujr', [[0xa85, 0xab9]]),
  script('Taml', [[0xb85, 0xbb9]]),
  script('Telu', [[0xc05, 0xc39]]),
  script('Knda', [[0xc85, 0xcb9]]),
  script('Mlym', [[0xd05, 0xd39]]),
  script('Sinh', [[0xd85, 0xdc6]]),
  script('Thai', [[0xe01, 0xe2e]], 'เป็นมนุษย์สุดประเสริฐเลิศคุณค่า'),
  script('Laoo', [[0xe81, 0xeae]]),
  script('Mymr', [[0x1000, 0x1021]]),
  script('Khmr', [[0x1780, 0x17a2]]),
  script('Ethi', [[0x1200, 0x1246]]),
  script('Hang', '가나다라마바사아자차카타파하', '다람쥐 헌 쳇바퀴에 타고파'),
  script(
    'Hrkt',
    [
      [0x3042, 0x3093],
      [0x30a2, 0x30f3],
    ],
    'いろはにほへと ちりぬるを',
  ),
  // The same in China, Taiwan and Japan.
  script('Hani', '一二三四五六七八九十天地人日月山水火木金土上下中大小', '山高月小，水落石出'),
];

/** Digits, and the signs of a text. */
export const DIGITS = '0123456789';
export const SIGNS = '.,:;…!?¡¿&@#%‰*§¶†‡•·°()[]{}/\\|¦-–—_\'"‘’“”‚„‹›«»+−×÷=≠<>≤≥±~^$€£¥¢©®™';

export interface Covered {
  readonly script: Script;
  /** The lines of its letters, of those that are there. */
  readonly lines: readonly string[];
  /** Only where none of its letters is missing. */
  readonly sentence?: string;
}

const isBlank = (sign: string): boolean => /\s/.test(sign);

/** Those with more than half of their letters: fonts of icons have some on theirs. */
export const coveredBy = (has: (sign: string) => boolean): readonly Covered[] =>
  SCRIPTS.flatMap((each) => {
    const lines = each.letters.map((line) => [...line].filter(has).join(''));
    const [got, all] = [lines, each.letters].map((some) => [...some.join('')].length);
    if ((got ?? 0) * 2 <= (all ?? 0)) return [];
    const { sentence } = each;
    const isWhole =
      sentence !== undefined && [...sentence].every((sign) => isBlank(sign) || has(sign));
    return [{ script: each, lines, ...(isWhole ? { sentence } : {}) }];
  });
