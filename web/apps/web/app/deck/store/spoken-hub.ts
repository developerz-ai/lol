// The hub, its refusals in the deck's words. What the framework says of a request that got no
// answer, or the hub of its own data, is for a log and not for a person.
import type { Problem } from '@web/protocol';
import { relayError } from './error';
import type { Hub } from './hub';

export type HubCode =
  | 'no_network'
  | 'no_hub'
  | 'signed_out'
  | 'bad_address'
  | 'relays_full'
  | 'relay_unknown';

const SIGNED_OUT: HubCode = 'signed_out';

const CODES: Readonly<Record<string, HubCode>> = {
  X_UNAUTHENTICATED: SIGNED_OUT,
  X_SESSION_EXPIRED: SIGNED_OUT,
  X_LOL_ACCOUNT_GONE: SIGNED_OUT,
  X_LOL_HUB_ADDRESS: 'bad_address',
  X_LOL_HUB_RELAYS_FULL: 'relays_full',
  X_LOL_HUB_RELAY_UNKNOWN: 'relay_unknown',
};

export interface Speech {
  readonly words: (code: HubCode) => Problem;
  /** Whether this device has a network at all. */
  readonly online: () => boolean;
  /** Nobody is signed in any more; told before the refusal reaches whoever asked. */
  readonly signedOut: () => void;
}

export const spokenHub = (hub: Hub, { words, online, signedOut }: Speech): Hub => {
  const ask = async <T>(asked: Promise<T>): Promise<T> => {
    try {
      return await asked;
    } catch (error) {
      const known = CODES[String((error as { readonly code?: unknown } | null)?.code)];
      if (known === SIGNED_OUT) signedOut();
      throw relayError(words(known ?? (online() ? 'no_hub' : 'no_network')));
    }
  };
  return {
    start: () => ask(hub.start()),
    access: (relay) => ask(hub.access(relay)),
    add: (input) => ask(hub.add(input)),
    rename: (relay, name) => ask(hub.rename(relay, name)),
    remove: (relay) => ask(hub.remove(relay)),
  };
};
