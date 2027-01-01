// Whether what came from outside is what it says it is. A relay is somebody else's program: what
// it sends is looked at once, where it arrives, and the pages can trust the types from there on.
//
// Each check gives back a copy with the fields this page knows, so what a newer relay adds is
// passed over. A field that has to be there and is not, or is something else, costs the row it is
// in; one that may be missing is left out; a list goes on without the row.

import { asShown } from '../parts/from-relay';

/** The value when it fits, `undefined` when it does not. */
export type Fit<T> = (value: unknown) => T | undefined;

type Needed<T> = { [K in keyof T]-?: Record<never, never> extends Pick<T, K> ? never : K }[keyof T];
type Needs<T> = { readonly [K in Needed<T>]: Fit<T[K]> };
type May<T> = { readonly [K in Exclude<keyof T, Needed<T>>]-?: Fit<Exclude<T[K], undefined>> };

export const isRecord = (value: unknown): value is Readonly<Record<string, unknown>> =>
  typeof value === 'object' && value !== null && !Array.isArray(value);

export const text: Fit<string> = (value) => (typeof value === 'string' ? value : undefined);

/** What something is called, for the eye alone: nothing is found or asked for by it. */
export const called: Fit<string> = (value) =>
  typeof value === 'string' ? asShown(value) : undefined;

/** One that something is found by. */
export const id: Fit<string> = (value) => (value === '' ? undefined : text(value));

export const flag: Fit<boolean> = (value) => (typeof value === 'boolean' ? value : undefined);

/** JSON can say 1e999, which is Infinity. */
export const number: Fit<number> = (value) => (Number.isFinite(value) ? Number(value) : undefined);

const between =
  (least: number, most: number): Fit<number> =>
  (value) => {
    const one = number(value);
    return one !== undefined && one >= least && one <= most ? one : undefined;
  };

/** Bytes, tokens, seconds, dollars. */
export const amount = between(0, Number.MAX_SAFE_INTEGER);

/** `Intl` throws at a time no `Date` can have. */
export const moment = between(0, 8.64e15);

/** Percent, for bars: a rounding over the edge is no reason to lose a row. */
export const percent: Fit<number> = (value) => {
  const one = number(value);
  return one === undefined ? undefined : Math.min(100, Math.max(0, one));
};

export const oneOf =
  <T extends string>(...all: readonly T[]): Fit<T> =>
  (value) =>
    all.find((one) => one === value);

export const orNull =
  <T>(fit: Fit<T>): Fit<T | null> =>
  (value) =>
    value === null ? null : fit(value);

/** Either of two; the first that fits. */
export const either =
  <A, B>(a: Fit<A>, b: Fit<B>): Fit<A | B> =>
  (value) =>
    a(value) ?? b(value);

/** What does not fit is left out; something that is no list does not fit. */
export const list =
  <T>(fit: Fit<T>): Fit<readonly T[]> =>
  (value) => {
    if (!Array.isArray(value)) return undefined;
    const all: T[] = [];
    for (const each of value) {
      const one = fit(each);
      if (one !== undefined) all.push(one);
    }
    return all;
  };

/** `needs` and `may`: the fields of `T`, all of them, or it does not compile. */
export const row =
  <T extends object>(needs: Needs<T>, may: May<T>): Fit<T> =>
  (value) => {
    if (!isRecord(value)) return undefined;
    const out: Record<string, unknown> = {};
    for (const [name, fit] of Object.entries<Fit<unknown>>(needs)) {
      const field = fit(value[name]);
      if (field === undefined) return undefined;
      out[name] = field;
    }
    for (const [name, fit] of Object.entries<Fit<unknown>>(may)) {
      const field = fit(value[name]);
      if (field !== undefined) out[name] = field;
    }
    return out as T;
  };

/** A name a table has, and not one every object has. */
export const isKnown = <T extends object>(table: T, name: unknown): name is keyof T & string =>
  typeof name === 'string' && Object.hasOwn(table, name);
