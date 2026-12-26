// `<relay>/<id>` in the deck, `<id>` on the wire: the one place that turns one into the other.
import type { Box, Session } from '@web/protocol';
import type { DeckId } from './types';

export const deckId = (relay: string, id: string): DeckId => `${relay}/${id}`;

/** The relay's part: also of a relay's own id. */
export const relayPart = (id: DeckId): string => {
  const slash = id.indexOf('/');
  return slash < 0 ? id : id.slice(0, slash);
};

export const wireId = (id: DeckId): string => id.slice(id.indexOf('/') + 1);

export const boxIn = (relay: string, box: Box): Box => ({ ...box, id: deckId(relay, box.id) });

export const sessionIn = (relay: string, session: Session): Session => ({
  ...session,
  id: deckId(relay, session.id),
  box: deckId(relay, session.box),
  beside: session.beside === null ? null : deckId(relay, session.beside),
});

const ID_FIELDS = ['box', 'session', 'beside', 'like'] as const;

/** A request with its ids as the relay knows them. */
export const inputOut = (input: object): object => {
  const out: Record<string, unknown> = { ...input };
  for (const field of ID_FIELDS) {
    const id = out[field];
    if (typeof id === 'string') out[field] = wireId(id);
  }
  if (Array.isArray(out.boxes)) out.boxes = out.boxes.map((id) => wireId(String(id)));
  return out;
};

const BOX_CALLS: ReadonlySet<string> = new Set(['box.add', 'box.edit']);
const SESSION_CALLS: ReadonlySet<string> = new Set(['session.start', 'session.resume']);

/** An answer that is a box or a session, with its ids as the deck knows them. */
export const answerIn = (relay: string, name: string, out: unknown): unknown => {
  if (BOX_CALLS.has(name)) return boxIn(relay, out as Box);
  return SESSION_CALLS.has(name) ? sessionIn(relay, out as Session) : out;
};
