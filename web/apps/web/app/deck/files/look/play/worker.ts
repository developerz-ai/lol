// The part of the service worker that a film needs. A browser's player asks an address for the parts
// it is at, and no relay has one: so the worker asks the page, and gives on what it gets.
import { type Asked, PLAY, type Told } from './address';

interface Event {
  readonly request: {
    readonly url: string;
    readonly destination: string;
    readonly headers: { get(name: string): string | null };
  };
  readonly clientId: string;
  respondWith(answer: Promise<Response>): void;
  stopImmediatePropagation(): void;
}

export interface WorkerScope {
  addEventListener(type: 'fetch', hear: (event: Event) => void): void;
  readonly clients: {
    get(id: string): Promise<{ postMessage(asked: Asked, ports: MessagePort[]): void } | undefined>;
  };
}

/**
 * It runs as text in the worker: nothing from outside of it is there but what it is given. A window
 * that was closed answers no more; a slow line has two minutes for a part of half a megabyte.
 */
export const answerPlays = (scope: WorkerScope, play: string, longest = 120_000): void => {
  const gone = (status: number): Response => new Response(null, { status });
  const answer = async ({ request, clientId }: Event, id: string): Promise<Response> => {
    // Whether there is such a worker at all.
    if (id === 'ping') return gone(204);
    // For a player alone: opened as a page it would be one of ours, with whatever is in the file.
    if (request.destination !== 'video' && request.destination !== 'audio') return gone(404);
    const page = await scope.clients.get(clientId);
    if (page === undefined) return gone(404);
    const { port1, port2 } = new MessageChannel();
    let late: ReturnType<typeof setTimeout> | undefined;
    const told = new Promise<Told>((resolve) => {
      port1.onmessage = ({ data }) => resolve(data);
      late = setTimeout(() => resolve({ status: 504, headers: {}, body: null }), longest);
    });
    try {
      page.postMessage({ play: id, range: request.headers.get('range') }, [port2]);
      const { status, headers, body } = await told;
      return new Response(body, { status, headers });
    } finally {
      clearTimeout(late);
      port1.close();
    }
  };
  // Before the one of the framework, which would ask the server.
  scope.addEventListener('fetch', (event) => {
    const { pathname, origin } = new URL(event.request.url);
    if (origin !== location.origin || !pathname.startsWith(play)) return;
    event.stopImmediatePropagation();
    event.respondWith(answer(event, pathname.slice(play.length)));
  });
};

/** In front of the worker the framework writes. */
export const withPlays = (worker: string): string =>
  `(${answerPlays.toString()})(self,${JSON.stringify(PLAY)});\n${worker}`;
