// What is typed for a terminal that is not there yet. Nobody waits for a shell to come before they
// type; without this the first letters go into the one that had the keys before, or nowhere.

export interface Early {
  /** All that was typed at this place so far. */
  of(place: string): string;
  put(place: string, text: string): void;
  /** The place has become a session, or a place on its page. */
  moved(from: string, to: string): void;
  /** Once, for the terminal itself: with Enter as the key says it. */
  take(place: string): string;
  /** Nothing came of it. */
  drop(place: string): void;
}

export const createEarly = (): Early => {
  const typed = new Map<string, string>();
  const of = (place: string): string => typed.get(place) ?? '';
  return {
    of,
    put: (place, text) => void typed.set(place, text),
    moved: (from, to) => {
      const text = of(from);
      typed.delete(from);
      if (text !== '') typed.set(to, text);
    },
    take: (place) => {
      const text = of(place);
      typed.delete(place);
      return text.replaceAll('\n', '\r');
    },
    drop: (place) => void typed.delete(place),
  };
};
