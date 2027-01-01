// What the switcher offers, and which of it fits what was typed.

export interface Target {
  readonly id: string;
  /** `start`: something new in one folder, or on one server. */
  readonly kind: 'session' | 'box' | 'action' | 'start';
  readonly name: string;
  /** Of a server. */
  readonly country?: string | undefined;
  /** What else it is found by: the goal, the host. */
  readonly more: string;
  /** The server it is on. */
  readonly on: string;
  /** The key that leads there from anywhere. */
  readonly keys?: string | undefined;
  readonly run: () => void;
}

/** Shown before anything is typed; what can be started, on each server, only answers a search. */
const MOST = 40;

const plain = (text: string): string => text.normalize('NFKD').toLowerCase();

/** How well one word fits: the start of the name, of a word in it, inside it, then of the rest. */
const wordScore = (word: string, name: string, more: string): number => {
  if (name.startsWith(word)) return 4;
  const at = name.indexOf(word);
  if (at > 0) return /[^\p{L}\p{N}]/u.test(name.charAt(at - 1)) ? 3 : 2;
  return more.includes(word) ? 1 : 0;
};

/** Every word has to fit somewhere. The order given breaks ties: what needs you comes first. */
export const find = (targets: readonly Target[], typed: string): readonly Target[] => {
  const words = plain(typed).split(/\s+/).filter(Boolean);
  if (words.length === 0) return targets.filter((one) => one.kind !== 'start').slice(0, MOST);
  return targets
    .map((target) => {
      const name = plain(target.name);
      const rest = plain(`${target.on} ${target.more}`);
      const scores = words.map((word) => wordScore(word, name, rest));
      const fits = scores.every((score) => score > 0);
      return { target, score: fits ? scores.reduce((sum, score) => sum + score, 0) : 0 };
    })
    .filter((each) => each.score > 0)
    .toSorted((a, b) => b.score - a.score)
    .slice(0, MOST)
    .map((each) => each.target);
};
