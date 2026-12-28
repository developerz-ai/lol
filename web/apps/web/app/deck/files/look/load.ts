// Where the viewers come from. Whatever the deck can `import()` is weighed with it, and kept by the
// service worker on every device: megabytes that few open. So they are the island of a page of their
// own, and this reads there what that is called in the release that is out now.
import { clientTransport } from '@ultimat3/core/page';
import { once } from '../../parts/later';
import type { LookIsland } from './contract';

const PAGE = '/deck/files/look';
const ENTRY = /\sdata-x-entry="(\/islands\/[^"]+)"/;

export const loadLook = once(async (): Promise<LookIsland> => {
  const page = await clientTransport({ method: 'GET', url: PAGE, responseType: 'text' });
  return import(ENTRY.exec(page)?.[1] ?? '');
});
