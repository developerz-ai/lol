// A new task begins where one is: on this server, in this folder.
import type { Deck } from '../store/types';
import type { Place, Sheet } from './place';

export const startHere = (deck: Pick<Deck, 'session'>, place: Place): Sheet => {
  if (place.at === 'box') return { name: 'start', box: place.box };
  if (place.at !== 'session') return { name: 'start' };
  const session = deck.session(place.session);
  return session === undefined
    ? { name: 'start' }
    : { name: 'start', box: session.box, dir: session.dir };
};
