// What the store asks the hub for: who is signed in, the relays, and a token for one of them.
import type { Me } from '@web/protocol';
import { browserClient } from '../../../shared/browser-client';
import type { Access } from './connection';
import type { HubRelay } from './types';

export interface Hub {
  start(): Promise<{
    readonly me: Me;
    /** `access`: good for a connection that begins now. */
    readonly relays: readonly (HubRelay & { readonly access?: Access })[];
  }>;
  access(relay: string): Promise<Access>;
  /** One that is there already is given back. */
  add(input: {
    readonly address: string;
    readonly name?: string | undefined;
  }): Promise<{ readonly relay: HubRelay; readonly access: Access }>;
  rename(relay: string, name: string): Promise<void>;
  remove(relay: string): Promise<void>;
}

export const browserHub = (): Hub => ({
  start: () => browserClient.deckStart({}),
  access: (relay) => browserClient.relayToken({ relay }),
  add: ({ address, name }) =>
    browserClient.relayAdd(name === undefined ? { address } : { address, name }),
  rename: async (id, name) => {
    await browserClient.relayRename({ id, name });
  },
  remove: async (id) => {
    await browserClient.relayRemove({ id });
  },
});
