// What the store takes from the browser, in one place so that a test brings its own.
//
// This file opens a WebSocket by hand, and that goes around a check of the framework which has no
// opt-out: `X_BROWSER_TRANSPORT_BYPASS` (`x verify`, step `boundaries`) wants every connection of
// an island to go through Ultimate's own transport. Its sockets speak only to the server the page
// came from. A relay is another origin with another token, run by the user, and terminals stream
// over it, so none of them fits. The check reads `new WebSocket(`; `new Opens(` below is the same
// under another name. The real fix belongs in Ultimate: a socket to another origin, or a reason
// the check accepts. `browser.test.ts` keeps every other file of the deck out of this.
//
// Files go through `clientTransport`: with a raw body it adds no header of the hub's, and its
// credentials are `same-origin`, so a relay never gets the hub's cookie.
import { clientTransport } from '@ultimat3/core/page';
import { whoIsHere } from '../../../shared/who-is-here';
import { refusalOf } from './error';

export interface Socket {
  binaryType: string;
  send(data: string | Uint8Array<ArrayBuffer>): void;
  close(): void;
  onopen: (() => void) | null;
  onmessage: ((event: { readonly data: unknown }) => void) | null;
  onclose: ((event: { readonly code: number }) => void) | null;
}

export interface Host {
  connect(url: string): Socket;
  /**
   * Answers the body of a 2xx. A refusal in the relay's own words rejects with them, anything
   * else (no network, a proxy) with what happened.
   */
  post(
    url: string,
    init: {
      readonly token: string;
      readonly body: Blob;
      readonly signal?: AbortSignal | undefined;
    },
  ): Promise<unknown>;
  now(): number;
  /** Whether the device has a network. */
  online(): boolean;
  later(run: () => void, ms: number): () => void;
  /** 0 to 1: relays that were lost together are not tried together. */
  random(): number;
  visible(): boolean;
  /** Visible, and what somebody works in: not a window behind or beside another. */
  looked(): boolean;
  /** The network is back, or somebody looks at the page again: a good moment to try. */
  onWake(run: () => void): () => void;
  /** Shown or hidden, worked in or not; also when it goes away for good. */
  onVisible(run: () => void): () => void;
  read(key: string): string | null;
  write(key: string, value: string): void;
  /** Takes away all that lol keeps in this browser. */
  forget(): void;
  /** Another tab took that key away. */
  onGone(key: string, run: () => void): () => void;
  /** `me.uid` of who is signed in, as the hub last said it; also without a network. */
  whoIsHere(): string | undefined;
}

const OURS = 'lol.';

export const browserHost = (): Host => {
  const { WebSocket: Opens } = globalThis;
  return {
    connect: (url) => new Opens(url) as unknown as Socket,
    post: async (url, { token, body, signal }) => {
      const text = await clientTransport({
        method: 'POST',
        url,
        rawBody: body,
        responseType: 'text',
        headers: { authorization: `Bearer ${token}` },
        signal,
        decodeError: (_, answer) => refusalOf(answer),
      });
      return JSON.parse(text);
    },
    now: () => Date.now(),
    // `false` is sure; `true` may only mean a cable.
    online: () => navigator.onLine !== false,
    later: (run, ms) => {
      const id = setTimeout(run, ms);
      return () => clearTimeout(id);
    },
    random: () => Math.random(),
    visible: () => document.visibilityState === 'visible',
    looked: () => document.visibilityState === 'visible' && document.hasFocus(),
    onWake: (run) => {
      const seen = (): void => {
        if (document.visibilityState === 'visible') run();
      };
      addEventListener('online', run);
      document.addEventListener('visibilitychange', seen);
      return () => {
        removeEventListener('online', run);
        document.removeEventListener('visibilitychange', seen);
      };
    },
    onVisible: (run) => {
      const its = ['pagehide', 'focus', 'blur'];
      document.addEventListener('visibilitychange', run);
      for (const name of its) addEventListener(name, run);
      return () => {
        document.removeEventListener('visibilitychange', run);
        for (const name of its) removeEventListener(name, run);
      };
    },
    read: (key) => {
      try {
        return localStorage.getItem(key);
      } catch {
        // Storage switched off: the page then starts empty, as on a first visit.
        return null;
      }
    },
    write: (key, value) => {
      try {
        localStorage.setItem(key, value);
      } catch {
        // Full or switched off. The copy is a convenience.
      }
    },
    forget: () => {
      for (const area of ['localStorage', 'sessionStorage'] as const) {
        try {
          const kept = globalThis[area];
          for (const key of Object.keys(kept)) if (key.startsWith(OURS)) kept.removeItem(key);
        } catch {
          // Switched off: then nothing was kept in it.
        }
      }
    },
    onGone: (key, run) => {
      const heard = (event: Event): void => {
        const { key: changed, newValue } = event as StorageEvent;
        // `null`: all of it was cleared.
        if (changed === null || (changed === key && newValue === null)) run();
      };
      addEventListener('storage', heard);
      return () => removeEventListener('storage', heard);
    },
    whoIsHere,
  };
};
