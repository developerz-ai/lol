// From a file or a folder to where one goes on with it: a terminal there, a task about it.

import type { Nav } from '../../nav/nav';
import { type NewShell, placeOfShell } from '../../nav/new-terminal';
import type { Deck, DeckId } from '../../store/types';
import { above, from, isIn } from '../paths';

export interface LeadsOf {
  readonly deck: Pick<Deck, 'call' | 'session'>;
  readonly nav: Pick<Nav, 'go' | 'open'>;
  readonly box: DeckId;
  /** The terminal or the task that the window was opened from. */
  readonly of: DeckId;
}

export const createLeads = ({ deck, nav, box, of }: LeadsOf) => ({
  /** Opens a terminal in this folder, beside the task the window belongs to, and goes there. */
  terminal: async (dir: string): Promise<void> => {
    const session = deck.session(of);
    const beside = session?.kind === 'lol' ? session.id : session?.beside;
    const shell: NewShell = { box, dir, kind: 'shell', ...(beside && { beside }) };
    nav.go(placeOfShell(await deck.call(box, 'session.start', shell)));
  },
  /** The sheet for a new task, in the repository this is in, with its name in what is asked. */
  task: (path: string, kind: 'dir' | 'file', root: string | undefined): void => {
    const dir = root !== undefined && isIn(root, path) ? root : kind === 'dir' ? path : above(path);
    const text = path === dir ? undefined : `@${from(dir, path)} `;
    nav.open({ name: 'start', box, dir, text });
  },
});

export type Leads = ReturnType<typeof createLeads>;
