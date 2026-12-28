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

const momentOf = (value: number, places: number, is1904: boolean): Moment => {
  const all = secondsOf(value, places);
  const day = Math.floor(all / DAY_SECONDS) + (is1904 ? TO_1904 : 0);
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

/**
 * The parts of a date in the order they are written, words between them as they are. `undefined`: a
 * day that no program shows.
 */
export const dateWith = (
  parts: readonly (DatePart | string)[],
  is1904: boolean,
): ((value: number) => string | undefined) => {
  const letters = parts.filter((part) => typeof part !== 'string');
  const places = letters.find(({ sign }) => sign === '.')?.many ?? 0;
  const isHalf = letters.some(({ sign }) => sign === 'a');
  const last = is1904 ? LAST_DAY - TO_1904 : LAST_DAY;
  return (value) => {
    if (value < 0 || value >= last + 1) return undefined;
    const at = momentOf(value, places, is1904);
    const all = secondsOf(value, places);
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

/** `2024-01-05T10:20:00`, as some files have it, in the days of the file. */
export const daysOf = (iso: string, is1904: boolean): number | undefined => {
  const [, date, time] =
    /^(\d{4}-\d\d-\d\d)?T?(\d\d:\d\d(?::\d\d(?:\.\d{1,9})?)?)?Z?$/.exec(iso) ?? [];
  if (date === undefined && time === undefined) return undefined;
  const ms = Date.parse(`${date ?? '1899-12-30'}T${time ?? '00:00'}Z`);
  if (Number.isNaN(ms)) return undefined;
  const days = (ms - Date.UTC(1899, 11, 30)) / DAY_MS;
  if (date === undefined) return days;
  return is1904 ? days - TO_1904 : days <= NO_DAY ? days - 1 : days;
};
