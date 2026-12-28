// Numbers as a sheet shows them: a pattern such as `#,##0.00;[Red]-#,##0.00` or `d mmm yyyy`, one part
// for what is above zero, one for below, one for zero and one for text. ECMA-376 part 1, 18.8.30-31.
//
// Left out, so that the plain number stands there: conditions (`[<100]`), fractions (`# ?/?`), words
// between digits (`000-00-0000`), powers in steps of three (`##0.0E+0`). Left out and not missed: blanks
// that only line things up, what a pattern does to text, and colours: where nothing but a colour says
// that a number is below zero, or nothing at all, a minus does here. Months and days have their English
// names, whatever language it asks for; years are never those of an emperor. A date it cannot read stays
// one: `2024-01-05`.
import { type DatePart, dateWith } from './date';

export interface Format {
  /** Its numbers are days. */
  readonly isDate: boolean;
  /** A number in it is a text of digits. */
  readonly isText: boolean;
  show(value: number): string;
}

/** No program takes a longer pattern. */
const MOST_SIGNS = 255;
/**
 * Those that a file names by a number only. 14 and 22 are written as the computer of the reader writes
 * dates; which day `1/5` is depends on it, so here is the one order that everybody reads alike.
 */
const KNOWN: Readonly<Record<number, string>> = {
  1: '0',
  2: '0.00',
  3: '#,##0',
  4: '#,##0.00',
  5: '$#,##0_);($#,##0)',
  6: '$#,##0_);[Red]($#,##0)',
  7: '$#,##0.00_);($#,##0.00)',
  8: '$#,##0.00_);[Red]($#,##0.00)',
  9: '0%',
  10: '0.00%',
  11: '0.00E+00',
  12: '# ?/?',
  13: '# ??/??',
  14: 'yyyy-mm-dd',
  15: 'd-mmm-yy',
  16: 'd-mmm',
  17: 'mmm-yy',
  18: 'h:mm AM/PM',
  19: 'h:mm:ss AM/PM',
  20: 'h:mm',
  21: 'h:mm:ss',
  22: 'yyyy-mm-dd h:mm',
  37: '#,##0_);(#,##0)',
  38: '#,##0_);[Red](#,##0)',
  39: '#,##0.00_);(#,##0.00)',
  40: '#,##0.00_);[Red](#,##0.00)',
  41: '_(* #,##0_);_(* (#,##0);_(* "-"_);_(@_)',
  42: '_($* #,##0_);_($* (#,##0);_($* "-"_);_(@_)',
  43: '_(* #,##0.00_);_(* (#,##0.00);_(* "-"??_);_(@_)',
  44: '_($* #,##0.00_);_($* (#,##0.00);_($* "-"??_);_(@_)',
  45: 'mm:ss',
  46: '[h]:mm:ss',
  47: 'mm:ss.0',
  48: '##0.0E+0',
  49: '@',
};
/** Dates in the languages of East Asia: which one is which depends on the language. */
const isAsian = (id: number): boolean => (id >= 27 && id <= 36) || (id >= 50 && id <= 58);

const PIECES =
  /"(?<quoted>[^"]*)"|\\(?<escaped>[\s\S])|(?<filler>[_*])[\s\S]|\[(?<bracket>[^\]]*)\]|(?<general>General)|(?<half>AM\/PM|A\/P)|(?<power>E[+-]0+)|(?<date>([ymdhs])\9*)|(?<year>e+)|(?<era>g+)|(?<digits>[#0?][#0?,]*(?:\.[#0?]*)?,*|\.[#0?]+,*)|(?<other>[\s\S])/gi;

/** As many digits as such programs keep: `0.1 + 0.2` is 0.3 there. */
const DIGITS = 15;

/** Without a pattern. */
export const general = (value: number): string =>
  String(Number(value.toPrecision(DIGITS))).replace(
    /e([+-])(\d+)$/,
    (_, sign: string, power: string) => `E${sign}${power.padStart(2, '0')}`,
  );

type Show = (value: number) => string | undefined;
type Piece = string | (DatePart & { readonly pattern?: string });

/** `#,##0.00`, `0.0,,`; `shift` moves the point to the right. */
const amountWith = (pattern: string, shift: number): Show => {
  // Each comma at the end is for three digits that are left out.
  const kept = pattern.replace(/,+(?=\.|$)/g, '');
  const [whole = '', decimals = ''] = kept.split('.');
  const isGrouped = whole.includes(',');
  const digits = whole.replaceAll(',', '');
  const least = digits.includes('0') ? digits.length - digits.indexOf('0') : 0;
  const moved = shift - 3 * (pattern.length - kept.length);
  return (value) => {
    // By its digits and not by arithmetic: 1.005 to two places is 1.01, as people round.
    const [signs, power] = value.toExponential(DIGITS - 1).split('e');
    const all = Math.round(Number(`${signs}e${Number(power) + moved + decimals.length}`));
    if (all >= 1e21) return undefined;
    const written = String(all).padStart(decimals.length + 1, '0');
    const point = written.length - decimals.length;
    const before = written.slice(0, point).replace(/^0$/, '').padStart(least, '0');
    const after = written.slice(point);
    let end = after.length;
    while (end > decimals.lastIndexOf('0') + 1 && after[end - 1] === '0') end -= 1;
    const grouped = isGrouped ? before.replace(/\B(?=(?:\d{3})+$)/g, ',') : before;
    return kept.includes('.') ? `${grouped}.${after.slice(0, end)}` : grouped;
  };
};

/** `0.00E+00` */
const powerWith = (pattern: string, power: string): Show | undefined => {
  const places = /^[#0?]\.?([#0?]*)$/.exec(pattern)?.[1]?.length;
  if (places === undefined || (places > 0 && pattern[1] !== '.')) return undefined;
  // What is behind the digits that are kept is noise, and no browser writes more than a hundred.
  const kept = Math.min(places, DIGITS - 1);
  return (value) => {
    // By its digits, as an amount is.
    const [digits, tens] = value.toExponential(DIGITS - 1).split('e');
    const all = Math.round(Number(`${digits}e${kept}`));
    const written = Number(`${all}e${Number(tens) - kept}`).toExponential(kept);
    const [signs = '', by = ''] = written.split('e');
    const sign = by.startsWith('-') ? '-' : power[1] === '+' ? '+' : '';
    const filled = signs + '0'.repeat(places - kept);
    return `${filled}E${sign}${by.slice(1).padStart(power.length - 2, '0')}`;
  };
};

const CONDITION = /^[<>=]/;
const COLOUR = /^(?:black|blue|cyan|green|magenta|red|white|yellow|color ?\d+)$/i;
/** That a number is below zero, as banks and Japan write it as well, and as arrows do. */
const SIGNS = [...'-\u2212\u2013(▲△▼▽↓'];

/** `undefined`: there is something in it that is not read here. */
const pieceOf = (found: Readonly<Record<string, string | undefined>>): Piece | undefined => {
  const { quoted, escaped, filler, bracket, general: plain, half, power } = found;
  const { date, year, era, digits, other } = found;
  if (quoted !== undefined || escaped !== undefined) return quoted ?? escaped;
  if (filler !== undefined) return filler === '_' ? ' ' : '';
  if (bracket !== undefined) {
    if (/^(?:h+|m+|s+)$/i.test(bracket)) {
      const sign = bracket[0]?.toLowerCase() ?? '';
      return { sign: `[${sign === 'm' ? 'n' : sign}`, many: bracket.length };
    }
    // `$€-407` is a currency and a language; colours and ways to write digits are not shown.
    if (bracket.startsWith('$')) return bracket.slice(1).replace(/-[^-]*$/, '');
    return CONDITION.test(bracket) ? undefined : '';
  }
  if (plain !== undefined) return { sign: 'general', many: 1 };
  if (half !== undefined) return { sign: 'a', many: half.length === 5 ? 2 : 1 };
  if (power !== undefined) return { sign: 'power', many: 1, pattern: power };
  if (date !== undefined) return { sign: date[0]?.toLowerCase() ?? '', many: date.length };
  if (year !== undefined) return { sign: 'y', many: 4 };
  if (era !== undefined) return '';
  if (digits !== undefined) return { sign: '0', many: 1, pattern: digits };
  // A letter that means nothing here means something there.
  return other === '%' ? { sign: '%', many: 1 } : /[a-z@]/i.test(other ?? '') ? undefined : other;
};

const DATES = new Set(['y', 'm', 'd', 'h', 's', 'a', '[h', '[n', '[s']);
const isDatePart = (piece: Piece | undefined): boolean =>
  typeof piece === 'object' && DATES.has(piece.sign);

/** `m` beside hours or seconds is minutes, wherever words stand between them. */
const withMinutes = (pieces: readonly Piece[]): readonly Piece[] => {
  const letters = pieces.filter((piece) => isDatePart(piece)) as DatePart[];
  return pieces.map((piece) => {
    if (typeof piece === 'string' || piece.sign !== 'm' || piece.many > 2) return piece;
    const at = letters.indexOf(piece);
    const [before, after] = [letters[at - 1]?.sign, letters[at + 1]?.sign];
    const isMinutes = before === 'h' || before === '[h' || after === 's';
    return isMinutes ? { ...piece, sign: 'n' } : piece;
  });
};

const dateOf = (pieces: readonly (Piece | undefined)[], is1904: boolean): Show => {
  const parts = pieces.map((piece) => {
    if (typeof piece !== 'object' || isDatePart(piece)) return piece;
    // Parts of a second.
    const isPart = /^\.0{1,3}$/.test(piece.pattern ?? '');
    return isPart ? { sign: '.', many: (piece.pattern ?? '').length - 1 } : undefined;
  });
  if (parts.every((part) => part !== undefined)) return dateWith(withMinutes(parts), is1904);
  return anyDate(is1904);
};

const [YEAR, MONTH, DAY] = [
  { sign: 'y', many: 4 },
  { sign: 'm', many: 2 },
  { sign: 'd', many: 2 },
];
const TIME = [{ sign: 'h', many: 1 }, ':', { sign: 'n', many: 2 }, ':', { sign: 's', many: 2 }];

/** The day, the time, or both: whatever there is. */
const anyDate = (is1904: boolean): Show => {
  const day = [YEAR, '-', MONTH, '-', DAY];
  const [days, time, both] = [day, TIME, [...day, ' ', ...TIME]].map((parts) =>
    dateWith(parts, is1904),
  );
  return (value) => (value < 1 ? time : value % 1 === 0 ? days : both)?.(value);
};

const numberOf = (pieces: readonly (Piece | undefined)[]): Show | undefined => {
  const signs = pieces.map((piece) => (typeof piece === 'object' ? piece.sign : ''));
  const [first, second] = pieces.filter(
    (piece) => typeof piece === 'object' && piece.sign !== '%',
  ) as (Piece & object)[];
  const isPower = second?.sign === 'power';
  const many = signs.filter((sign) => sign !== '' && sign !== '%').length;
  if (pieces.includes(undefined) || many > (isPower ? 2 : 1)) return undefined;
  const shift = 2 * signs.filter((sign) => sign === '%').length;
  let show: Show | undefined = () => '';
  if (first?.sign === 'general') show = general;
  else if (first?.pattern !== undefined) {
    show = isPower
      ? powerWith(first.pattern, second.pattern ?? '')
      : amountWith(first.pattern, shift);
  }
  if (show === undefined || first?.sign === 'power') return undefined;
  return (value) => {
    const amount = show(value);
    if (amount === undefined) return undefined;
    return pieces
      .map((piece) =>
        typeof piece === 'string'
          ? piece
          : piece === first
            ? amount
            : piece?.sign === '%'
              ? '%'
              : '',
      )
      .join('');
  };
};

interface Part {
  readonly isDate: boolean;
  readonly show: Show | undefined;
}

const partOf = (pieces: readonly (Piece | undefined)[], is1904: boolean): Part => {
  const isDate = pieces.some(isDatePart);
  return { isDate, show: isDate ? dateOf(pieces, is1904) : numberOf(pieces) };
};

type Pieces = readonly (Piece | undefined)[];
/** Without the blanks: these say nothing. */
const wordsOf = (pieces: Pieces): string =>
  pieces
    .filter((piece) => typeof piece === 'string')
    .join('')
    .replace(/\s+/g, '');

/**
 * Whether an amount below zero has no sign that one above it has not: the hyphen of `USD-` is none.
 * Then a colour told them apart, which is not shown here.
 */
const isAlike = (above: Pieces, below: Pieces): boolean => {
  const [others, own] = [wordsOf(above), wordsOf(below)];
  const isMore = (sign: string) => own.split(sign).length > others.split(sign).length;
  return (
    below.some((piece) => typeof piece === 'object' && ['0', 'general'].includes(piece.sign)) &&
    !SIGNS.some(isMore)
  );
};

const GENERAL: Format = { isDate: false, isText: false, show: general };

export const formatOf = (pattern: string, is1904: boolean): Format => {
  if (pattern === '' || pattern.length > MOST_SIGNS) return GENERAL;
  const written: (Piece | undefined)[][] = [[]];
  let isForText = false;
  let hasCondition = false;
  let hasColour = false;
  for (const { groups = {} } of pattern.matchAll(PIECES)) {
    if (groups.other === ';') written.push([]);
    else {
      isForText ||= groups.other === '@';
      hasCondition ||= CONDITION.test(groups.bracket ?? '');
      // Of the first two parts: the others are for zero and for text.
      hasColour ||= written.length < 3 && COLOUR.test(groups.bracket ?? '');
      written.at(-1)?.push(pieceOf(groups));
    }
  }
  // The last is for text when it says so, and the fourth always is. With a condition nobody knows which
  // part is meant, so none of them is read.
  const parts = (hasCondition ? [written.flat()] : written)
    .slice(0, isForText ? Math.min(3, written.length - 1) : 3)
    .map((pieces) => partOf(pieces, is1904));
  const [first] = parts;
  if (first === undefined) return { ...GENERAL, isText: true };
  const [above = [], below = []] = written;
  const needsMinus = parts.length === 1 || (hasColour && isAlike(above, below));
  return {
    isDate: first.isDate,
    isText: false,
    show: (value) => {
      const nth = value < 0 && parts.length > 1 ? 1 : value === 0 && parts.length > 2 ? 2 : 0;
      const { isDate, show } = parts[nth] ?? first;
      const shown = isDate && value < 0 ? undefined : show?.(Math.abs(value));
      if (shown === undefined) return general(value);
      return `${value < 0 && needsMinus ? '-' : ''}${shown.trim()}`;
    },
  };
};

/** One that a file names by its number, and says nothing else of. */
export const knownFormat = (id: number, is1904: boolean): Format => {
  if (!isAsian(id)) return formatOf(KNOWN[id] ?? '', is1904);
  const show = anyDate(is1904);
  return { isDate: true, isText: false, show: (value) => show(value) ?? general(value) };
};
