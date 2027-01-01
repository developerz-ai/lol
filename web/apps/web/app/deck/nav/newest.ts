// The page brings itself up to date. The browser keeps it, so that it opens on any network, and a
// new release waits beside it for the next open. An installed app is hardly ever opened: it is
// brought to the front as it was left. So whoever comes back to it has it asked for a new release,
// and gets that before they have touched anything; whoever is at work is told, and chooses when.
import { hasDrafts } from '../files/drafts';
import { isSaying } from '../session/on-way';
import { isSending } from '../store/upload';

/** So long nobody has looked. By then the page has let go of its terminals as well. */
export const UNSEEN_MS = 45_000;
/** Somebody who has done nothing so long after they came reads, or waits for something. */
export const JUST_CAME_MS = 20_000;
/** Looked at all day, it asks every so often, and more often only for somebody who comes back. */
export const ASK_EVERY_MS = 10 * 60_000;
export const ASK_APART_MS = 30_000;

export interface Newest {
  readonly worker: Pick<
    ServiceWorkerContainer,
    'controller' | 'addEventListener' | 'removeEventListener'
  >;
  readonly page: Pick<Document, 'visibilityState' | 'addEventListener' | 'removeEventListener'>;
  /** Nothing is open that waits for an answer: the place is in the address, and drafts are kept. */
  readonly isFree: () => boolean;
  readonly reload: () => void;
  /** Has the browser look whether there is a new release. */
  readonly ask: () => void;
  /** There is one, and somebody is at work here. */
  readonly tell: () => void;
  readonly now: () => number;
  readonly later: (run: () => void, ms: number) => () => void;
  /** Only while the page is seen. */
  readonly every: (run: () => void, ms: number) => () => void;
}

const TOUCHES = ['pointerdown', 'keydown', 'wheel'] as const;

export const staysNewest = (newest: Newest): (() => void) => {
  const { worker, page, isFree, reload, ask, tell, now, later, every } = newest;
  /** The first one a browser gets is not a newer one; those after it are. */
  let isKept = worker.controller !== null;
  let isOld = false;
  let isTold = false;
  let isTouched = false;
  let cameAt = now();
  let askedAt = cameAt; // the browser itself looks when a page is opened
  let callOff: (() => void) | undefined;
  const look = (): void => {
    callOff?.();
    callOff = undefined;
    if (!isOld) return;
    if (page.visibilityState !== 'visible') {
      callOff = later(() => {
        if (isFree()) reload();
      }, UNSEEN_MS);
      return;
    }
    if (isTold) return;
    if (!isTouched && now() - cameAt <= JUST_CAME_MS && isFree()) {
      reload();
      return;
    }
    isTold = true;
    tell();
  };
  const changed = (): void => {
    isOld = isKept;
    isKept = true;
    isTold = false;
    look();
  };
  const askAgain = (): void => {
    if (now() - askedAt < ASK_APART_MS) return;
    askedAt = now();
    ask();
  };
  const turned = (): void => {
    if (page.visibilityState === 'visible') {
      cameAt = now();
      isTouched = false;
      if (!isOld) askAgain();
    }
    look();
  };
  const touched = (): void => {
    isTouched = true;
  };
  worker.addEventListener('controllerchange', changed);
  page.addEventListener('visibilitychange', turned);
  for (const touch of TOUCHES)
    page.addEventListener(touch, touched, { capture: true, passive: true });
  const stop = every(askAgain, ASK_EVERY_MS);
  return () => {
    callOff?.();
    stop();
    worker.removeEventListener('controllerchange', changed);
    page.removeEventListener('visibilitychange', turned);
    for (const touch of TOUCHES) page.removeEventListener(touch, touched, { capture: true });
  };
};

const PICKED: readonly string[] = ['checkbox', 'radio', 'file'];
/** Its text would be gone. What is written to lol is there again, and so is a terminal. */
const isWritten = (field: HTMLInputElement): boolean =>
  field.value !== '' &&
  !PICKED.includes(field.type) &&
  field.getAttribute('data-kept') === null &&
  field.getAttribute('class')?.includes('xterm-helper') !== true;

/** No sheet, no question, no file or line on its way, and nothing written that is kept in this tab alone. */
export const nothingOpen = (
  sheet: unknown,
  page: Pick<Document, 'querySelector' | 'querySelectorAll'>,
): boolean =>
  sheet === undefined &&
  page.querySelector('dialog[open]') === null &&
  !isSending() &&
  !isSaying() &&
  !hasDrafts() &&
  ![...page.querySelectorAll<HTMLInputElement>('input, textarea')].some(isWritten);
