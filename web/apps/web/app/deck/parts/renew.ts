// A script of this page that does not come: the release it is of is gone, or the network is. Loading
// the page again brings the one that is there now.
import { createContext, useContext } from 'solid-js';

export interface Renewal {
  readonly page: Pick<Document, 'querySelector'>;
  readonly online: () => boolean;
  /** Nobody would lose anything. */
  readonly isFree: () => boolean;
  /** Of this tab, and there after it was loaded again. */
  readonly kept: () => Pick<Storage, 'getItem' | 'setItem'>;
  readonly reload: () => void;
}

const KEY = 'lol.renewed';

/**
 * Loads the page again when that is no loss, and answers whether it does. Once for a release: a
 * script that is missing in the new page as well would have it load for ever.
 */
export const createRenew = ({ page, online, isFree, kept, reload }: Renewal): (() => boolean) => {
  let isLeaving = false;
  return () => {
    if (isLeaving) return true;
    if (!online() || !isFree()) return false;
    const release = page.querySelector('[data-x-entry]')?.getAttribute('data-x-entry') ?? '';
    try {
      if (kept().getItem(KEY) === release) return false;
      kept().setItem(KEY, release);
    } catch {
      // A browser that keeps nothing could not tell the second time from the first.
      return false;
    }
    isLeaving = true;
    reload();
    return true;
  };
};

export const RenewContext = createContext<() => boolean>();
export const useRenew = (): (() => boolean) => useContext(RenewContext);
