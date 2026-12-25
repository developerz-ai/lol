// A new task begins where one is: on this server, in this folder.
import type { Deck, DeckId } from '../store/types';
import { inView } from './new-terminal';
import type { Place, Sheet } from './place';

/** `on`: the server whose button was pressed; what is in view counts there too, if it is on it. */
export const startHere = (deck: Pick<Deck, 'session'>, place: Place, on?: DeckId): Sheet => {
  const session = inView(deck, place);
  const box = on ?? session?.box ?? (place.at === 'box' ? place.box : undefined);
  if (box === undefined) return { name: 'start' };
  return session?.box === box ? { name: 'start', box, dir: session.dir } : { name: 'start', box };
};
