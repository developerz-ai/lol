// A file as it is, onto the disk of whoever looks at it. It is put together in the browser: a relay
// hands out parts and no address one could load it from.
import { createSignal, onCleanup } from 'solid-js';
import type { Source } from './source';

/** More than this a browser may not hold. */
const MOST = 512 * 1024 * 1024;
/** Until then the browser has taken it. */
const TAKEN_MS = 60_000;

export interface Download {
  /** From 0 to 1 while it runs. */
  part(): number | undefined;
  start(): Promise<void>;
  stop(): void;
}

export const createDownload = (
  name: string,
  sourceFor: (signal: AbortSignal) => Source,
): Download => {
  const [part, setPart] = createSignal<number>();
  let running: AbortController | undefined;
  const stop = (): void => {
    running?.abort();
    running = undefined;
    setPart(undefined);
  };
  onCleanup(() => running?.abort());
  return {
    part,
    stop,
    start: async () => {
      stop();
      const mine = new AbortController();
      running = mine;
      setPart(0);
      try {
        // Never by its own type: opened by mistake it must not be a page of ours.
        const blob = await sourceFor(mine.signal).blob(
          MOST,
          'application/octet-stream',
          (got, of) => {
            if (!mine.signal.aborted) setPart(got / of);
          },
        );
        const link = document.createElement('a');
        link.href = URL.createObjectURL(blob);
        link.download = name;
        link.click();
        setTimeout(() => URL.revokeObjectURL(link.href), TAKEN_MS);
      } catch (error) {
        if (!mine.signal.aborted) throw error;
      } finally {
        if (running === mine) stop();
      }
    },
  };
};
