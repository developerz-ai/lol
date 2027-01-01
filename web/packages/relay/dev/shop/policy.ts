// The long file of the scripted shop: as it is in the last commit, and as it is now, with changes that
// are far apart.
export const policyBefore = `import type { Order } from '../order';

/** How long somebody can send a thing back, by where it was sent to. */
export interface Window {
  /** Two letters, as in the address. */
  readonly country: string;
  readonly days: number;
  /** Whether the way back is paid for by the shop. */
  readonly isFree: boolean;
}

const DAY = 86_400_000;

/** By law it is 14 days in the EU; more is a promise of the shop. */
export const WINDOWS: readonly Window[] = [
  { country: 'at', days: 30, isFree: true },
  { country: 'be', days: 30, isFree: true },
  { country: 'ch', days: 14, isFree: false },
  { country: 'cz', days: 30, isFree: true },
  { country: 'de', days: 30, isFree: true },
  { country: 'dk', days: 30, isFree: true },
  { country: 'es', days: 30, isFree: true },
  { country: 'fi', days: 30, isFree: true },
  { country: 'fr', days: 30, isFree: true },
  { country: 'gb', days: 14, isFree: false },
  { country: 'ie', days: 30, isFree: true },
  { country: 'it', days: 30, isFree: true },
  { country: 'nl', days: 30, isFree: true },
  { country: 'no', days: 14, isFree: false },
  { country: 'pl', days: 30, isFree: true },
  { country: 'pt', days: 30, isFree: true },
  { country: 'se', days: 30, isFree: true },
  { country: 'us', days: 14, isFree: false },
];

const USUAL: Window = { country: '', days: 14, isFree: false };

export const windowOf = (country: string): Window =>
  WINDOWS.find((one) => one.country === country.toLowerCase()) ?? USUAL;

/** What cannot come back, whoever asks. */
const FINAL: ReadonlySet<string> = new Set(['gift-card', 'food', 'made-to-order']);

export const isFinal = (kind: string): boolean => FINAL.has(kind);

export interface Ask {
  readonly order: Order;
  readonly kind: string;
  readonly country: string;
  readonly arrivedAt: number;
  readonly now: number;
}

export type Answer =
  | { readonly ok: true; readonly isFree: boolean }
  | { readonly ok: false; readonly why: string };

const no = (why: string): Answer => ({ ok: false, why });

/** Whether this may be sent back now, and if not, in words for the customer. */
export const mayReturn = ({ order, kind, country, arrivedAt, now }: Ask): Answer => {
  if (order.packedAt === null) return no('It has not been sent yet: cancel it instead.');
  if (isFinal(kind)) return no('This cannot be sent back.');
  const { days, isFree } = windowOf(country);
  if (now - arrivedAt > days * DAY) {
    return no('It is more than ' + days + ' days since it arrived.');
  }
  return { ok: true, isFree };
};

/** The last day, for the page of the order. */
export const lastDay = (country: string, arrivedAt: number): Date =>
  new Date(arrivedAt + windowOf(country).days * DAY);

/** Orders over this are looked at by a person before the money goes back. */
const BY_HAND_CENTS = 50_000;

export const needsPerson = (order: Order): boolean =>
  order.lines.reduce((sum, line) => sum + line.refunded, 0) > BY_HAND_CENTS;

export interface Step {
  readonly name: 'asked' | 'on-its-way' | 'checked' | 'paid';
  readonly label: string;
}

/** What the customer sees on the way, in this order. */
export const STEPS: readonly Step[] = [
  { name: 'asked', label: 'You asked for it' },
  { name: 'on-its-way', label: 'It is on its way to us' },
  { name: 'checked', label: 'We have looked at it' },
  { name: 'paid', label: 'You have your money back' },
];

export const nextStep = (name: Step['name']): Step | undefined =>
  STEPS[STEPS.findIndex((step) => step.name === name) + 1];

/** Half of the shipping is given back where only a part of the order is. */
const PART_OF_SHIPPING = 0.5;

export const shippingBack = (order: Order, shipping: number): number => {
  const all = order.lines.every((line) => line.refunded > 0);
  if (all) return shipping;
  return Math.round(shipping * PART_OF_SHIPPING);
};

/** Said to the customer in the mail that goes out with the money. */
export const wordsFor = (country: string): string => {
  const { isFree } = windowOf(country);
  if (isFree) return 'The way back was on us.';
  return 'The way back was paid by you, as we said when you ordered.';
};

export interface Parcel {
  readonly grams: number;
  /** The longest side, in millimetres. */
  readonly longest: number;
}

/** What the post takes, from the smallest to the largest. */
const SIZES = [
  { name: 'letter', grams: 500, longest: 353 },
  { name: 'small', grams: 2_000, longest: 600 },
  { name: 'parcel', grams: 10_000, longest: 1_200 },
  { name: 'large', grams: 31_500, longest: 2_000 },
] as const;

export type Size = (typeof SIZES)[number]['name'];

/** The smallest label it fits; what fits none is fetched by a van. */
export const labelFor = ({ grams, longest }: Parcel): Size | 'van' =>
  SIZES.find((size) => grams <= size.grams && longest <= size.longest)?.name ?? 'van';

/** In cents, for those who pay for the way back. */
const COSTS: Readonly<Record<Size | 'van', number>> = {
  letter: 160,
  small: 490,
  parcel: 790,
  large: 1_690,
  van: 4_900,
};

export const costOf = (parcel: Parcel, country: string): number =>
  windowOf(country).isFree ? 0 : COSTS[labelFor(parcel)];

/** A few days for the post, so that nobody is late who sent it in time. */
const GRACE_DAYS = 3;

export const isLate = (country: string, arrivedAt: number, sentAt: number): boolean =>
  sentAt - arrivedAt > (windowOf(country).days + GRACE_DAYS) * DAY;

/** For the report at the end of the month. */
export const countLate = (
  country: string,
  returns: readonly { readonly arrivedAt: number; readonly sentAt: number }[],
): number => returns.filter((one) => isLate(country, one.arrivedAt, one.sentAt)).length;
`;

const EDITS: readonly (readonly [was: string, now: string])[] = [
  [
    `import type { Order } from '../order';
`,
    `import type { Order } from '../order';
import { type Reason, REASONS } from './reasons';
`,
  ],
  [
    `  { country: 'gb', days: 14, isFree: false },
`,
    `  { country: 'gb', days: 30, isFree: false },
`,
  ],
  [
    `  readonly country: string;
  readonly arrivedAt: number;
  readonly now: number;
`,
    `  readonly country: string;
  /** Unset until the customer has said why. */
  readonly reason?: Reason;
  readonly arrivedAt: number;
  readonly now: number;
`,
  ],
  [
    `export const mayReturn = ({ order, kind, country, arrivedAt, now }: Ask): Answer => {
  if (order.packedAt === null) return no('It has not been sent yet: cancel it instead.');
  if (isFinal(kind)) return no('This cannot be sent back.');
  const { days, isFree } = windowOf(country);
`,
    `export const mayReturn = ({ order, kind, country, reason, arrivedAt, now }: Ask): Answer => {
  if (order.packedAt === null) return no('It has not been sent yet: cancel it instead.');
  // What came broken goes back whatever it is, and at our cost.
  if (reason !== undefined && REASONS[reason].isOurs) return { ok: true, isFree: true };
  if (isFinal(kind)) return no('This cannot be sent back.');
  const { days, isFree } = windowOf(country);
`,
  ],
  [
    `/** Half of the shipping is given back where only a part of the order is. */
const PART_OF_SHIPPING = 0.5;

export const shippingBack = (order: Order, shipping: number): number => {
  const all = order.lines.every((line) => line.refunded > 0);
  if (all) return shipping;
  return Math.round(shipping * PART_OF_SHIPPING);
};
`,
    `export const shippingBack = (order: Order, shipping: number): number =>
  order.lines.every((line) => line.refunded > 0) ? shipping : 0;
`,
  ],
  [
    `  large: 1_690,
  van: 4_900,
`,
    `  large: 1_890,
  van: 5_400,
`,
  ],
];

export const policyNow = EDITS.reduce(
  (text, [was, now]) => text.replace(was, () => now),
  policyBefore,
);
