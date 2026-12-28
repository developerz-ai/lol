// Dates as a sheet has them: a number of days, and its part after the point is the time of the day.
// Day 1 is the first of January 1900, and day 60 is the 29th of February 1900, which never was: the
// first program of this kind had it, so all do. In a file that counts from 1904 day 0 is the first
// of January. ECMA-376 part 1, 18.17.4.

const DAY_SECONDS = 86_400;
const DAY_MS = DAY_SECONDS * 1000;
/** From the first day of 1900 to that of 1904. */
const TO_1904 = 1462;
const NO_DAY = 60;
/** The last of December 9999; no program shows a later one. */
const LAST_DAY = 2_958_465;
const MONTHS = `January February March April May June July August September October November
  December`.split(/\s+/);
const WEEK = 'Sunday Monday Tuesday Wednesday Thursday Friday Saturday'.split(' ');

export interface Moment {
  readonly year: number;
  /** 1 to 12. */
  readonly month: number;
  readonly day: number;
  readonly weekday: string;
  /** Since midnight, with its parts. */
  readonly seconds: number;
}

const two = (value: number): string => String(value).padStart(2, '0');

/** To so many places of a second: what is 10:20 stands in the file as 0.430555555555556. */
const secondsOf = (value: number, places: number): number => {
  const parts = 10 ** places;
  return Math.round(value * DAY_SECONDS * parts) / parts;
};

/** `undefined`: a day that no program shows. */
const momentOf = (all: number, is1904: boolean): Moment | undefined => {
  const day = Math.floor(all / DAY_SECONDS) + (is1904 ? TO_1904 : 0);
  if (day > LAST_DAY) return undefined;
  // After the day that never was they are one less.
  const date = new Date(Date.UTC(1899, 11, day < NO_DAY ? 31 : 30) + day * DAY_MS);
  const [month, inMonth] =
    day === NO_DAY ? [2, 29] : day === 0 ? [1, 0] : [date.getUTCMonth() + 1, date.getUTCDate()];
  return {
    year: day === 0 ? 1900 : date.getUTCFullYear(),
    month,
    day: inMonth,
    weekday: WEEK[(day + 6) % 7] ?? '',
    seconds: all - Math.floor(all / DAY_SECONDS) * DAY_SECONDS,
  };
};

/** One letter of a pattern, as often as it stands there; with `[` it is of all the time, not of a day. */
export interface DatePart {
  readonly sign: string;
  readonly many: number;
}

/** Of a second, where no time is shown: 0.9 seconds before midnight are not the next day. */
const DAY_PLACES = 3;

/**
 * The parts of a date in the order they are written, words between them as they are. `undefined`: a
 * day that no program shows. A time is rounded to what is shown of a second and takes the day with it;
 * a day alone is the one the number is on, but for what a sum of times is off by. SheetJS, which is
 * held against Excel, and LibreOffice do so with a day alone, and the first with a time as well.
 */
export const dateWith = (
  parts: readonly (DatePart | string)[],
  is1904: boolean,
): ((value: number) => string | undefined) => {
  const letters = parts.filter((part) => typeof part !== 'string');
  const isDay = letters.every(({ sign }) => 'ymd'.includes(sign));
  const places = isDay ? DAY_PLACES : (letters.find(({ sign }) => sign === '.')?.many ?? 0);
  const isHalf = letters.some(({ sign }) => sign === 'a');
  return (value) => {
    const all = secondsOf(value, places);
    const at = value < 0 ? undefined : momentOf(all, is1904);
    if (at === undefined) return undefined;
    const month = MONTHS[at.month - 1] ?? '';
    const hour = Math.floor(at.seconds / 3600);
    const say = ({ sign, many }: DatePart): string => {
      const long = (number: number) => String(Math.floor(number)).padStart(many, '0');
      switch (sign) {
        case 'y':
          return many < 3 ? two(at.year % 100) : String(at.year);
        case 'm':
          if (many < 3) return long(at.month);
          return many === 3 ? month.slice(0, 3) : many === 5 ? month.slice(0, 1) : month;
        case 'd':
          if (many < 3) return long(at.day);
          return many === 3 ? at.weekday.slice(0, 3) : at.weekday;
        case 'h':
          return long(isHalf ? ((hour + 11) % 12) + 1 : hour);
        case 'n':
          return long((at.seconds / 60) % 60);
        case 's':
          return long(at.seconds % 60);
        case '.':
          return (at.seconds % 1).toFixed(many).slice(1);
        case 'a':
          return `${hour < 12 ? 'A' : 'P'}${many === 2 ? 'M' : ''}`;
        case '[h':
          return long(all / 3600);
        case '[n':
          return long(all / 60);
        default:
          return long(all);
      }
    };
    return parts.map((part) => (typeof part === 'string' ? part : say(part))).join('');
  };
};

/** Judged without its time: with it the last of February 1900 is beyond the day that never was. */
const dayOf = (date: string, is1904: boolean): number | undefined => {
  if (date === '1900-02-29' && !is1904) return NO_DAY;
  const at = new Date(`${date}T00:00Z`);
  // Some browsers take the 30th of February for a day in March.
  if (at.getUTCDate() !== Number(date.slice(-2))) return undefined;
  const days = (at.getTime() - Date.UTC(1899, 11, 30)) / DAY_MS;
  const day = is1904 ? days - TO_1904 : days <= NO_DAY ? days - 1 : days;
  return day < 0 ? undefined : day;
};

/**
 * `2024-01-05T10:20:00`, as some files have it, in the days of the file. `undefined`: it is no day, or
 * one before the first that the file can count.
 */
export const daysOf = (iso: string, is1904: boolean): number | undefined => {
  const [, date, time] =
    /^(\d{4}-\d\d-\d\d)?T?(\d\d:\d\d(?::\d\d(?:\.\d{1,9})?)?)?Z?$/.exec(iso) ?? [];
  if (date === undefined && time === undefined) return undefined;
  const day = date === undefined ? 0 : dayOf(date, is1904);
  const part = Date.parse(`1970-01-01T${time ?? '00:00'}Z`) / DAY_MS;
  if (day === undefined || Number.isNaN(part)) return undefined;
  // `24:00` is the next day, and behind the 28th of February 1900 that is the 1st of March.
  const isPast = part === 1 && day === NO_DAY - 1 && !is1904;
  return day + part + (isPast ? 1 : 0);
};
