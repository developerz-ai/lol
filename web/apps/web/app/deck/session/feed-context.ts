// The feed as signals: each row reads its own block again when that block changed, and no other.
import type { Session } from '@web/protocol';
import { type Accessor, createContext, createSignal, onCleanup, useContext } from 'solid-js';
import type { DeckId } from '../store/types';
import type { Block, Lane, Now } from './blocks';
import { equal } from './equal';
import type { Feed } from './feed';

export interface SessionPlace {
  readonly id: DeckId;
  readonly feed: Feed;
  readonly session: () => Session;
}

export const SessionContext = createContext<SessionPlace>();

export const useSession = (): SessionPlace => useContext(SessionContext);

type Watch = (run: () => void) => () => void;

/** `read()` as a signal that is read again whenever `watch` says so. */
const live = <T>(watch: Watch, read: () => T): Accessor<T> => {
  const [value, setValue] = createSignal<{ readonly it: T }>({ it: read() }, { equals: equal });
  onCleanup(watch(() => setValue({ it: read() })));
  return () => value().it;
};

export const useBlock = (key: string): Accessor<Block | undefined> => {
  const { feed } = useSession();
  return live(
    (run) => feed.watch(key, run),
    () => feed.transcript().block(key),
  );
};

export const useLane = (key: string): Accessor<Lane | undefined> => {
  const { feed } = useSession();
  return live(
    (run) => feed.watch(key, run),
    () => feed.transcript().lane(key),
  );
};

/** Anything about the feed as a whole. */
export const useFeed = <T>(feed: Feed, read: (feed: Feed) => T): Accessor<T> =>
  live(
    (run) => feed.listen(run),
    () => read(feed),
  );

export const useNow = (): Accessor<Now> => {
  const { feed } = useSession();
  return useFeed(feed, (each) => each.transcript().now());
};
