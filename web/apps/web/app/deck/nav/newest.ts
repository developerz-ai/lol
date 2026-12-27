// The page brings itself up to date. The browser keeps it, so that it opens on any network, and a
// new release waits beside it for the next open: a tab that is never closed would stay behind.

/** So long nobody has looked. By then the page has let go of its terminals as well. */
import { hasDrafts } from '../files/drafts';

export const UNSEEN_MS = 45_000;

export interface Newest {
  readonly worker: Pick<
    ServiceWorkerContainer,
    'controller' | 'addEventListener' | 'removeEventListener'
  >;
  readonly page: Pick<Document, 'visibilityState' | 'addEventListener' | 'removeEventListener'>;
  /** Nothing is open that waits for an answer: the place is in the address, and drafts are kept. */
  readonly isFree: () => boolean;
  readonly reload: () => void;
  readonly later: (run: () => void, ms: number) => () => void;
}

export const staysNewest = ({ worker, page, isFree, reload, later }: Newest): (() => void) => {
  /** The first one a browser gets is not a newer one; those after it are. */
  let isKept = worker.controller !== null;
  let isOld = false;
  let callOff: (() => void) | undefined;
  const look = (): void => {
    callOff?.();
    callOff = undefined;
    if (!isOld || page.visibilityState === 'visible') return;
    callOff = later(() => {
      if (isFree()) reload();
    }, UNSEEN_MS);
  };
  const changed = (): void => {
    isOld = isKept;
    isKept = true;
    look();
  };
  worker.addEventListener('controllerchange', changed);
  page.addEventListener('visibilitychange', look);
  return () => {
    callOff?.();
    worker.removeEventListener('controllerchange', changed);
    page.removeEventListener('visibilitychange', look);
  };
};

/** No sheet, no question, and nothing written that is kept in this tab alone. */
export const nothingOpen = (sheet: unknown, page: Pick<Document, 'querySelector'>): boolean =>
  sheet === undefined && page.querySelector('dialog[open]') === null && !hasDrafts();
