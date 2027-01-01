// What a typed line becomes, and what is kept of one that is not sent.
import type { Session } from '@web/protocol';

/** Work held to done, or a message that is answered. */
export type As = 'goal' | 'message';

/** What a line does in the state the task is in. */
export type Situation =
  /** lol works or asks: the line is read at its next step. */
  | 'running'
  /** The next line goes on with what stopped. */
  | 'paused'
  /** Its process is gone: the line starts it again. */
  | 'ended'
  | 'free';

export const situationOf = ({ state }: Pick<Session, 'state'>): Situation => {
  switch (state) {
    case 'queued':
    case 'starting':
    case 'working':
    case 'asking':
    case 'parked':
      return 'running';
    case 'paused':
    case 'blocked':
    case 'stopped':
      return 'paused';
    case 'ended':
      return 'ended';
    default:
      return 'free';
  }
};

/** `/goal …`, `!git status`: said as it is. `/src/a.ts is wrong` is words. */
const saysItself = (text: string): boolean => /^\s*(\/[a-z][\w.-]*(\s|$)|!)/.test(text);

/** The line for lol's prompt; empty when there is nothing to send. */
export const lineOf = (text: string, as: As, situation: Situation): string => {
  const words = text.trim();
  if (words === '' || as === 'message' || situation === 'running') return words;
  return saysItself(words) ? words : `/goal ${words}`;
};

/**
 * What stands in the field of these, oldest first, and what has no place in it. Words are one text.
 * A command takes all that is behind it as its own: with one among them the last stands alone.
 */
export const together = (
  all: readonly string[],
): { readonly text: string; readonly apart: readonly string[] } => {
  const lines = all.filter(Boolean);
  if (!lines.some(saysItself)) return { text: lines.join('\n'), apart: [] };
  return { text: lines.at(-1) ?? '', apart: lines.slice(0, -1) };
};

/** When nothing runs, what one types is mostly work; to stopped work, it is a word about it. */
export const usualAs = (situation: Situation): As => (situation === 'free' ? 'goal' : 'message');

/** `@path` put where the text ends, with room before and after. */
export const withPath = (text: string, path: string): string => {
  const gap = text === '' || /\s$/.test(text) ? '' : ' ';
  return `${text}${gap}@${path} `;
};

export interface Draft {
  readonly text: string;
  /** Unset: as is usual. */
  readonly as?: As | undefined;
  /** Sent, and not answered when this was kept. */
  readonly sent?: readonly string[] | undefined;
}

interface Kept extends Draft {
  readonly sent: readonly string[];
}

const NOTHING: Kept = { text: '', sent: [] };

type Store = Pick<Storage, 'getItem' | 'setItem' | 'removeItem'>;

const keyOf = (session: string): string => `lol.draft.${session}`;

/** What was typed and not sent, through a reload. A browser that keeps nothing is no reason to fail. */
export const readDraft = (store: () => Store, session: string): Kept => {
  try {
    const kept = JSON.parse(store().getItem(keyOf(session)) ?? '') as Partial<Draft>;
    if (typeof kept.text !== 'string') return NOTHING;
    const as = kept.as === 'goal' || kept.as === 'message' ? kept.as : undefined;
    const sent = Array.isArray(kept.sent) ? kept.sent.filter((one) => typeof one === 'string') : [];
    return { text: kept.text, as, sent };
  } catch {
    // Nothing kept, storage switched off, or cut short.
    return NOTHING;
  }
};

export const writeDraft = (store: () => Store, session: string, draft: Draft): void => {
  try {
    const { text, as, sent = [] } = draft;
    if (text === '' && as === undefined && sent.length === 0) store().removeItem(keyOf(session));
    else {
      const all = { text, as, sent: sent.length === 0 ? undefined : sent };
      store().setItem(keyOf(session), JSON.stringify(all));
    }
  } catch {
    // Full or switched off: the draft lives as long as the page.
  }
};
