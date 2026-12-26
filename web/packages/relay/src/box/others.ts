// The sessions of the user's own tmux on one box: started by hand, by an editor, by another tool.
// The page shows them, types into them and closes them; nothing else is done to them.
import type { Session } from '@web/protocol';
import { refuse } from '../problem';
import type { Other } from './probe';
import { viewOfOther } from './view';

export interface OthersEnv {
  readonly box: string;
  home(): string;
  changed(session: Session): void;
  gone(id: string): void;
  /** Ends the one that has this name there since `created`, and no other. */
  end(name: string, created: number): Promise<unknown>;
}

const GONE = () => refuse('not_found', 'This tmux session is not there any more.');

export class Others {
  readonly #env: OthersEnv;
  #list: readonly Other[] = [];
  /** This connection has told them. */
  #told = false;
  /** Closed here, and when each began; a look that began before that may still tell them. */
  readonly #ended = new Map<string, number>();

  constructor(env: OthersEnv) {
    this.#env = env;
  }

  /** A new connection tells them from the beginning. */
  begin(): void {
    this.#told = false;
  }

  list(): readonly Session[] {
    return this.#list.map((other) => this.#view(other));
  }

  hear(told: readonly Other[]): void {
    this.#told = true;
    const isEnded = ({ name, created }: Other): boolean => this.#ended.get(name) === created;
    const stale = new Set(told.filter(isEnded).map(({ name }) => name));
    for (const name of this.#ended.keys()) if (!stale.has(name)) this.#ended.delete(name);
    this.#keep(told.filter((other) => !isEnded(other)));
  }

  /**
   * What a terminal on it is attached to. They are told after our own sessions; until then tmux
   * itself says whether it is there, as a page that comes back asks at once.
   */
  tmux(name: string): { readonly name: string; readonly ours: false } {
    if (this.#told && !this.#has(name)) throw GONE();
    return { name, ours: false };
  }

  /**
   * The page has asked whether somebody means it, and says which one that was: an editor may have
   * begun another one under the same name since, with work in it.
   */
  async end(name: string, startedAt: number | undefined): Promise<void> {
    const other = this.#list.find((each) => each.name === name);
    if (other === undefined) throw GONE();
    if (this.#view(other).startedAt !== startedAt) {
      throw refuse('not_ours', 'Another terminal has this name by now. It was left alone.');
    }
    await this.#env.end(name, other.created);
    this.#ended.set(name, other.created);
    this.#keep(this.#list.filter((each) => each.name !== name || each.created !== other.created));
  }

  #has(name: string): boolean {
    return this.#list.some((other) => other.name === name);
  }

  #view(other: Other): Session {
    return viewOfOther(other, this.#env.box, this.#env.home());
  }

  #keep(next: readonly Other[]): void {
    const before = this.#list;
    this.#list = next;
    for (const other of next) this.#env.changed(this.#view(other));
    for (const other of before) {
      if (!this.#has(other.name)) this.#env.gone(this.#view(other).id);
    }
  }
}
