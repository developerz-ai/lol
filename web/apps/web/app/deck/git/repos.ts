// What git says of the folders somebody has in view: asked again every few seconds while they look,
// as an agent changes files all the time. One place for the sidebar and the files window, so that a
// repository both show is asked once.
import { visibleInterval } from '@ultimat3/core/page';
import type { ChangedFiles, Problem } from '@web/protocol';
import { createSignal } from 'solid-js';
import { equal } from '../session/equal';
import { useDeck } from '../store/context';
import { problemOf } from '../store/error';
import type { Deck, DeckId } from '../store/types';
import { ofDeck } from './of-deck';

/** The last answer, and why there is no newer one. */
export interface Said extends ChangedFiles {
  readonly why?: Problem | undefined;
}

export interface Repos {
  /** `undefined` until git has answered once. What it said stays when it can not be asked any more. */
  said(box: DeckId, dir: string): Said | undefined;
  /** Asks now, and again and again until the returned function is called. */
  hold(box: DeckId, dir: string): () => void;
  /** These were changed from here: whoever shows a repository they are in is told at once. */
  touched(box: DeckId, paths: readonly string[]): void;
}

const EVERY_MS = 4000;
/** A large repository is asked less often: git works for at most this share of the time. */
export const SHARE = 10;
/** Of those nobody looks at any more: what git said last is there when somebody comes back. */
const MOST = 50;

interface Entry {
  readonly box: DeckId;
  readonly dir: string;
  readonly said: () => Said | undefined;
  readonly tell: (said: Said) => void;
  last: Said | undefined;
  holders: number;
  /** Not before then. */
  next: number;
  /** Rises with each question: only the answer to the last one counts. */
  turn: number;
}

const isIn = (dir: string, path: string): boolean =>
  path === dir || path.startsWith(dir === '/' ? '/' : `${dir}/`);

export interface ReposHost {
  readonly now: () => number;
  /** Runs it every so often while the page is seen, until the returned function is called. */
  readonly every: (run: () => void, ms: number) => () => void;
}

const browser: ReposHost = { now: () => performance.now(), every: visibleInterval };

export const createRepos = (deck: Pick<Deck, 'call'>, host: ReposHost = browser): Repos => {
  const entries = new Map<string, Entry>();
  let stop: (() => void) | undefined;

  const entryOf = (box: DeckId, dir: string): Entry => {
    const key = `${box}\n${dir}`;
    const known = entries.get(key);
    if (known !== undefined) return known;
    const [said, setSaid] = createSignal<Said | undefined>();
    const entry: Entry = {
      ...{ box, dir, said, last: undefined, holders: 0, next: 0, turn: 0 },
      tell: (now) => {
        if (equal(entry.last, now)) return;
        entry.last = now;
        setSaid(now);
      },
    };
    entries.set(key, entry);
    for (const [each, { holders }] of entries) {
      if (entries.size <= MOST) break;
      if (holders === 0 && each !== key) entries.delete(each);
    }
    return entry;
  };

  const ask = (entry: Entry): void => {
    const { box, dir } = entry;
    entry.turn += 1;
    const { turn } = entry;
    const began = host.now();
    entry.next = Number.POSITIVE_INFINITY; // one question at a time
    const answered = (tell: () => void): void => {
      if (entry.turn !== turn) return;
      entry.next = host.now() + (host.now() - began) * SHARE;
      tell();
    };
    deck.call(box, 'files.changed', { box, dir }).then(
      ({ files, more, repo }) => answered(() => entry.tell({ files, more, ...(repo && { repo }) })),
      (error) =>
        answered(() => {
          const why = problemOf(error);
          // Of a server that is away the page says it already.
          if (why.code !== 'box_failed') return;
          entry.tell({ ...(entry.last ?? { files: [], more: false }), why });
        }),
    );
  };

  const look = (): void => {
    for (const entry of entries.values()) {
      if (entry.holders > 0 && host.now() >= entry.next) ask(entry);
    }
  };

  return {
    said: (box, dir) => entryOf(box, dir).said(),
    hold: (box, dir) => {
      const entry = entryOf(box, dir);
      entry.holders += 1;
      if (entry.holders === 1) ask(entry);
      stop ??= host.every(look, EVERY_MS);
      let held = true;
      return () => {
        if (!held) return;
        held = false;
        entry.holders -= 1;
        if ([...entries.values()].some(({ holders }) => holders > 0)) return;
        stop?.();
        stop = undefined;
      };
    },
    touched: (box, paths) => {
      for (const entry of entries.values()) {
        const root = entry.last?.repo?.root ?? entry.dir;
        const isHere = entry.box === box && paths.some((path) => isIn(root, path));
        if (isHere && entry.holders > 0) ask(entry);
      }
    },
  };
};

const reposOf = ofDeck((deck) => createRepos(deck));

/** The same for everybody on the page. */
export const useRepos = (): Repos => reposOf(useDeck());
