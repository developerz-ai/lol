// The pull request of the branch that is checked out. `gh` on the server asks GitHub for it each
// time, so it is asked when something was committed or pushed, and seldom else; once for the sidebar
// and the files window together.
import { visibleInterval } from '@ultimat3/core/page';
import type { Pr, Repo } from '@web/protocol';
import { createSignal } from 'solid-js';
import { equal } from '../session/equal';
import { problemOf } from '../store/error';
import type { Deck, DeckId } from '../store/types';
import { ofDeck } from './of-deck';
import type { ReposHost } from './repos';

export interface Pulls {
  /** `null`: there is none, or `gh` cannot say. `undefined`: nobody has said yet, or can. */
  of(box: DeckId, repo: Repo): Pr | null | undefined;
  /** Asks when this was not asked for yet, and from time to time until the returned function is called. */
  hold(box: DeckId, repo: Repo): () => void;
}

/** An open one: its checks end, somebody merges it. */
const OPEN_MS = 60_000;
/** Somebody may open one. */
const NONE_MS = 120_000;
const LOOK_MS = 10_000;

interface Entry {
  readonly pr: () => Pr | null | undefined;
  readonly tell: (pr: Pr | null | undefined) => void;
  readonly box: DeckId;
  readonly root: string;
  /** What was asked for: another one may be pushed by now. */
  at: string;
  holders: number;
  /** Not before then. */
  next: number;
  turn: number;
}

export const isOver = (pr: Pr): boolean => ['merged', 'closed'].includes(pr.state.toLowerCase());

const browser: ReposHost = { now: () => performance.now(), every: visibleInterval };

export const createPulls = (deck: Pick<Deck, 'call'>, host: ReposHost = browser): Pulls => {
  const entries = new Map<string, Entry>();
  let stop: (() => void) | undefined;

  /** By branch: what belongs to another one is not shown while this one is asked for. */
  const entryOf = (box: DeckId, { root, branch }: Repo): Entry => {
    const key = `${box}\n${root}\n${branch ?? ''}`;
    const known = entries.get(key);
    if (known !== undefined) return known;
    const [pr, setPr] = createSignal<Pr | null | undefined>(undefined, { equals: equal });
    const entry: Entry = {
      ...{ box, root, pr, at: '', holders: 0, next: Number.NEGATIVE_INFINITY, turn: 0 },
      tell: (now) => void setPr(now),
    };
    entries.set(key, entry);
    return entry;
  };

  const ask = (entry: Entry): void => {
    const { box, root } = entry;
    entry.turn += 1;
    const { turn } = entry;
    entry.next = Number.POSITIVE_INFINITY; // one question at a time
    const answered = (tell: () => number): void => {
      if (entry.turn === turn) entry.next = host.now() + tell();
    };
    deck.call(box, 'repo.pr', { box, dir: root }).then(
      (pr) =>
        answered(() => {
          entry.tell(pr);
          if (pr === null) return NONE_MS;
          return isOver(pr) ? Number.POSITIVE_INFINITY : OPEN_MS;
        }),
      (error) =>
        // A relay that does not know the question will not know it in a minute either.
        answered(() => (problemOf(error).code === 'invalid' ? Number.POSITIVE_INFINITY : OPEN_MS)),
    );
  };

  const look = (): void => {
    for (const entry of entries.values()) {
      if (entry.holders > 0 && host.now() >= entry.next) ask(entry);
    }
  };

  return {
    of: (box, repo) => entryOf(box, repo).pr(),
    hold: (box, repo) => {
      const entry = entryOf(box, repo);
      const at = `${repo.commit} ${repo.ahead}`;
      entry.holders += 1;
      if (entry.at !== at || host.now() >= entry.next) {
        entry.at = at;
        ask(entry);
      }
      stop ??= host.every(look, LOOK_MS);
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
  };
};

/** The same for everybody who shows a repository of this deck. */
export const pullsOf = ofDeck((deck) => createPulls(deck));

/** The one to show for a repository: until the server was asked, the one somebody else tells of. */
export const pullOf = (
  deck: Pick<Deck, 'call'>,
  box: DeckId,
  repo: Repo | undefined,
  known: Pr | undefined,
): Pr | undefined => {
  if (repo === undefined || repo.branch === null) return undefined;
  const said = pullsOf(deck).of(box, repo);
  return said === undefined ? known : (said ?? undefined);
};
