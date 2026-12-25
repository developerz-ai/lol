// The agent view's sentences that are more than one key.
import { count, decimal, duration } from '../parts/format';
import type { DeckTranslator } from '../parts/text';
import type { ToolCall } from './blocks';
import { type Deed, type Done, deedOf } from './calls';

export type Verb = Exclude<Deed, 'test' | 'check' | 'build' | 'git'>;

/** A command is run, whatever it is for; its words say the rest. */
export const verbOf = (call: Pick<ToolCall, 'name' | 'args'>): Verb =>
  call.name === 'bash' ? 'run' : (deedOf(call) as Verb);

/** "Read 6 files, ran the tests" */
export const deeds = (t: DeckTranslator, done: readonly Done[]): string => {
  const words = done.map(({ deed, count }) => t(`session.did.${deed}`, { count })).join(', ');
  return words.charAt(0).toLocaleUpperCase(t.locale) + words.slice(1);
};

/** `$3.10`, `~$3.10` where lol counted a part of it itself; nothing when nobody knows. */
export const money = (
  t: DeckTranslator,
  usd: number | null,
  estimated: boolean,
): string | undefined => {
  if (usd === null) return undefined;
  const cost = `$${decimal(t.locale, usd, 2)}`;
  return estimated ? t('session.head.cost', { cost }) : cost;
};

/** `router/glm-5.4` as one says it. */
export const modelName = (ref: string): string => ref.slice(ref.lastIndexOf('/') + 1);

export const tokens = (t: DeckTranslator, value: number): string => count(t.locale, value);

/** The hour, and the day where it is not today's. */
export const clock = (locale: string, at: number, now: number, zone?: string): string => {
  const day = (time: number): string =>
    new Intl.DateTimeFormat('en-CA', { timeZone: zone }).format(time);
  const hour = new Intl.DateTimeFormat(locale, {
    hour: '2-digit',
    minute: '2-digit',
    hourCycle: 'h23',
    timeZone: zone,
  }).format(at);
  if (day(at) === day(now)) return hour;
  const date = new Intl.DateTimeFormat(locale, {
    day: 'numeric',
    month: 'short',
    timeZone: zone,
  }).format(at);
  return `${date}, ${hour}`;
};

export const lasted = (t: DeckTranslator, from: number, to: number): string =>
  duration(t.locale, Math.max(0, to - from) / 1000);
