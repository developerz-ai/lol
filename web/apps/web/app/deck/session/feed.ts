// A session's events as they come, read into a transcript, and what was sent and is not back yet.
// No signals: the view listens, and asks for what it draws.
import type { Problem } from '@web/protocol';
import { problemOf } from '../store/error';
import type { Deck, DeckId } from '../store/types';
import { type Change, createTranscript, type Transcript } from './transcript';

export interface Feed {
  transcript(): Transcript;
  /** The relay answered: what is shown is what there is. */
  ready(): boolean;
  /** Why no events come any more. */
  why(): Problem | undefined;
  /** Older events are at the relay. */
  more(): boolean;
  /** Reads one older page; does nothing while one is on its way. */
  earlier(): Promise<void>;
  /** After every batch, before anything is drawn for it. */
  listen(run: (change: Change) => void): () => void;
  /** After a batch that changed this block or lane. */
  watch(key: string, run: () => void): () => void;
  /** Lines said here that lol has not written down yet, oldest first. */
  sent(): readonly string[];
  /** Rejects when it did not reach lol; the line is then not in `sent` any more. */
  say(text: string): Promise<void>;
  stop(): void;
}

const ALL: Change = { order: true, touched: null, now: true };
const SENT: Change = { order: false, touched: new Set(), now: true };

export const createFeed = (deck: Pick<Deck, 'follow' | 'call'>, session: DeckId): Feed => {
  let transcript = createTranscript();
  let ready = false;
  let why: Problem | undefined;
  /** The byte the oldest event read begins at. */
  let from = 0;
  /** Counts what began anew: a page that was asked for before is not this transcript's. */
  let life = 0;
  let reading = false;
  let sent: readonly string[] = [];
  const listeners = new Set<(change: Change) => void>();
  const watchers = new Map<string, Set<() => void>>();

  const tell = (change: Change): void => {
    for (const run of listeners) run(change);
    const { touched } = change;
    const keys = touched ?? watchers.keys();
    for (const key of keys) for (const run of watchers.get(key) ?? []) run();
  };

  const stop = deck.follow(session, {
    start: (at, todo) => {
      life += 1;
      from = at;
      ready = true;
      why = undefined;
      reading = false;
      sent = [];
      transcript = createTranscript(todo);
      tell(ALL);
    },
    events: ({ events }) => {
      const change = transcript.append(events);
      const said = events.filter((event) => event.t === 'say').length;
      if (said > 0 && sent.length > 0) sent = sent.slice(said);
      tell(change);
    },
    failed: (problem) => {
      why = problem;
      tell(SENT);
    },
  });

  return {
    transcript: () => transcript,
    ready: () => ready,
    why: () => why,
    more: () => from > 0,
    earlier: async () => {
      if (reading || from === 0) return;
      reading = true;
      const asked = life;
      try {
        const page = await deck.call(session, 'session.earlier', { session, before: from });
        if (asked !== life) return;
        // A page that brings nothing nearer would be asked for again without an end.
        from = page.from < from ? page.from : 0;
        tell(transcript.prepend(page.events));
      } finally {
        if (asked === life) reading = false;
      }
    },
    listen: (run) => {
      listeners.add(run);
      return () => listeners.delete(run);
    },
    watch: (key, run) => {
      const all = watchers.get(key) ?? new Set();
      all.add(run);
      watchers.set(key, all);
      return () => {
        all.delete(run);
        if (all.size === 0 && watchers.get(key) === all) watchers.delete(key);
      };
    },
    sent: () => sent,
    say: async (text) => {
      sent = [...sent, text];
      tell(SENT);
      try {
        await deck.call(session, 'session.say', { session, text });
      } catch (error) {
        const at = sent.lastIndexOf(text);
        if (at >= 0) sent = sent.toSpliced(at, 1);
        tell(SENT);
        throw error;
      }
    },
    stop: () => {
      life += 1;
      stop();
      listeners.clear();
      watchers.clear();
    },
  };
};

/** What an older page failed with, for the line at the top of the transcript. */
export const earlierOf = async (feed: Pick<Feed, 'earlier'>): Promise<Problem | undefined> => {
  try {
    await feed.earlier();
    return undefined;
  } catch (error) {
    return problemOf(error);
  }
};
