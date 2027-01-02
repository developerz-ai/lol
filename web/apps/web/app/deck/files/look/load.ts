// Where the viewers come from. Whatever the deck can `import()` is weighed with it, and kept by the
// service worker on every device: megabytes that few open. So they are the island of a page of their
// own, and this reads there what that is called in the release that is out now.
import { clientTransport } from '@ultimat3/core/page';
import type { FilePart, Problem } from '@web/protocol';
import { once } from '../../parts/later';
import type { useT } from '../../parts/text';
import { problemOf } from '../../store/error';
import type { Deck, DeckId } from '../../store/types';
import type { Draft } from '../drafts';
import { writtenAs } from '../line-ends';
import type { LookIsland, LookProps } from './contract';

const PAGE = '/deck/files/look';
const ENTRY = /\sdata-x-entry="(\/islands\/[^"]+)"/;

export const loadLook = once(async (): Promise<LookIsland> => {
  const page = await clientTransport({ method: 'GET', url: PAGE, responseType: 'text' });
  return import(ENTRY.exec(page)?.[1] ?? '');
});

/** Their script did not come. */
export const unloaded = (t: ReturnType<typeof useT>): Problem => ({
  code: 'unloaded',
  message: t('deck.unloaded.title'),
  fix: t('deck.unloaded.words'),
});

/** What they read a file of that server with. */
export const readerOn =
  (deck: Deck, box: DeckId): LookProps['read'] =>
  async (path, part) => {
    try {
      return await deck.call(box, 'files.bytes', { box, path, ...part });
    } catch (error) {
      return { why: problemOf(error) };
    }
  };

/** The same of a text that was typed and not saved: the file as a save would write it. */
export const partOf = (
  draft: Draft,
  { at, length }: { readonly at: number; readonly length: number },
): FilePart => {
  const all = new TextEncoder().encode(writtenAs(draft));
  const signs = Array.from(all.subarray(at, at + length), (byte) => String.fromCharCode(byte));
  return { bytes: btoa(signs.join('')), size: all.length, stamp: draft.stamp };
};
