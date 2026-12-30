// Numbers as the deck writes them: short, in the reader's locale, the same everywhere.

const formats = new Map<string, Intl.NumberFormat>();

const number = (locale: string, options: Intl.NumberFormatOptions): Intl.NumberFormat => {
  const key = `${locale} ${JSON.stringify(options)}`;
  const known = formats.get(key);
  if (known !== undefined) return known;
  const made = new Intl.NumberFormat(locale, options);
  formats.set(key, made);
  return made;
};

const unit = (locale: string, value: number, name: string, digits = 0): string =>
  number(locale, {
    style: 'unit',
    unit: name,
    unitDisplay: 'narrow',
    maximumFractionDigits: digits,
  }).format(value);

const BYTES = ['byte', 'kilobyte', 'megabyte', 'gigabyte', 'terabyte'] as const;
const STEP = 1024;

const GIGA = 3;
const MEGA = 2;

/** `850MB`, `5.2GB`, `23GB`: a digit after the point below ten, from the unit where it matters. */
export const bytes = (locale: string, value: number, fine = GIGA): string => {
  let left = Math.max(0, value);
  let step = 0;
  while (left >= STEP && step < BYTES.length - 1) {
    left /= STEP;
    step += 1;
  }
  const name = BYTES[step] ?? 'byte';
  return unit(locale, left, name, step >= fine && left < 10 ? 1 : 0);
};

/** Bytes a second. */
export const rate = (locale: string, value: number): string => `${bytes(locale, value, MEGA)}/s`;

export const percent = (locale: string, value: number): string =>
  number(locale, { style: 'percent', maximumFractionDigits: 0 }).format(value / 100);

export const count = (locale: string, value: number): string =>
  number(locale, { notation: 'compact', maximumFractionDigits: 1 }).format(value);

export const decimal = (locale: string, value: number, digits = 1): string =>
  number(locale, { minimumFractionDigits: digits, maximumFractionDigits: digits }).format(value);

/** `1 day`, `30 days`: for a sentence. */
export const days = (locale: string, value: number): string =>
  number(locale, { style: 'unit', unit: 'day', unitDisplay: 'long' }).format(value);

const MINUTE = 60;
const HOUR = 60 * MINUTE;
const DAY = 24 * HOUR;

/** `40s`, `34m`, `1h 20m`, `3d 4h`: never more than two parts. */
export const duration = (locale: string, seconds: number): string => {
  const whole = Math.max(0, Math.round(seconds));
  if (whole < MINUTE) return unit(locale, whole, 'second');
  if (whole < HOUR) return unit(locale, Math.round(whole / MINUTE), 'minute');
  const [large, small, first, second] =
    whole < DAY
      ? ([HOUR, MINUTE, 'hour', 'minute'] as const)
      : ([DAY, HOUR, 'day', 'hour'] as const);
  const rounded = Math.round(whole / small) * small;
  const rest = Math.floor((rounded % large) / small);
  const head = unit(locale, Math.floor(rounded / large), first);
  return rest === 0 ? head : `${head} ${unit(locale, rest, second)}`;
};

/** Of a used and total: whole percent, 0 where the total is not known. */
export const share = (part: { readonly used: number; readonly total: number }): number =>
  part.total > 0 ? Math.min(100, Math.round((part.used / part.total) * 100)) : 0;

/** So many letters tell folders apart whose names begin alike. */
const END = 12;

/** Where a path is cut when it is too long: before its last folder, or within it if that is long too. */
export const cutAt = (path: string): number =>
  Math.max(0, path.lastIndexOf('/'), path.length - END);
