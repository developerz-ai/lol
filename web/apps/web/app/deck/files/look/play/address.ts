// Where a film is asked for: at no server. The service worker answers there with parts that the page
// has read from the relay.
export const PLAY = '/deck/files/look/play/';

/** From the worker to the page, with a port to answer on. */
export interface Asked {
  readonly play: string;
  /** The `Range` header. */
  readonly range: string | null;
}

export interface Told {
  readonly status: number;
  readonly headers: Readonly<Record<string, string>>;
  readonly body: ArrayBuffer | null;
}
