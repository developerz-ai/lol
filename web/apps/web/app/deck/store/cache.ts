// The last known state, kept in the browser and painted at once on the next visit. A page that
// waits for a satellite shows what was true a while ago, and says how long ago.
import type { Box, Me, RelayInfo, Session } from '@web/protocol';
import type { Host } from './browser';
import { id, isRecord, list, moment, orNull, row, text } from './fit';
import { box, me, relayInfo, session } from './fit-model';
import type { HubRelay } from './types';

export interface KeptRelay extends HubRelay {
  readonly seenAt: number | null;
  readonly info: RelayInfo | null;
  /** As the relay sent them. */
  readonly boxes: readonly Box[];
  readonly sessions: readonly Session[];
}

export interface Kept {
  readonly me: Me;
  readonly relays: readonly KeptRelay[];
}

const KEY = 'lol.deck';
/** Another number: of what an older page kept only the owner is read. */
const VERSION = 1;

const keptRelay = row<KeptRelay>(
  {
    id,
    name: text,
    address: text,
    seenAt: orNull(moment),
    info: (value) => relayInfo(value) ?? null,
    boxes: list(box),
    sessions: list(session),
  },
  {},
);
const readable = row<Kept>({ me, relays: list(keptRelay) }, {});

const read = (host: Pick<Host, 'read'>): Kept | undefined => {
  try {
    const kept: unknown = JSON.parse(host.read(KEY) ?? 'null');
    return isRecord(kept) && kept.v !== VERSION
      ? readable({ me: kept.me, relays: [] })
      : readable(kept);
  } catch {
    // Cut off by a full disk.
    return undefined;
  }
};

/** The last visit was somebody else's: known, or it cannot be read whose it was. */
export const isOthers = (host: Pick<Host, 'read' | 'whoIsHere'>): boolean => {
  if (host.read(KEY) === null) return false;
  const owner = read(host)?.me.uid;
  const here = host.whoIsHere();
  return owner === undefined || (here !== undefined && owner !== here);
};

/** What the last visit left; nothing of anybody else, and then none of their drafts either. */
export const readKept = (
  host: Pick<Host, 'read' | 'write' | 'whoIsHere' | 'forget'>,
): Kept | undefined => {
  if (!isOthers(host)) return read(host);
  forgetKept(host);
  return undefined;
};

export const writeKept = (host: Pick<Host, 'write'>, kept: Kept): void => {
  host.write(KEY, JSON.stringify({ v: VERSION, ...kept }));
};

/** All that the deck ever put into this browser. */
export const forgetKept = (host: Pick<Host, 'write' | 'forget'>): void => {
  // Other tabs hear of a key that goes, and not of one that was not there.
  host.write(KEY, '');
  host.forget();
};

/** Another tab did: whoever was signed in there is not any more. */
export const onForgotten = (host: Pick<Host, 'onGone'>, run: () => void): (() => void) =>
  host.onGone(KEY, run);
