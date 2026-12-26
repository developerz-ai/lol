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
  /** Ends the one with this name there. */
  end(name: string): Promise<unknown>;
}

const GONE = () => refuse('not_found', 'This tmux session is not there any more.');

export class Others {
  readonly #env: OthersEnv;
  #list: readonly Other[] = [];
  /** This connection has told them. */
  #told = false;
  /** Closed here; a look that began before that may still tell them. */
  readonly #ended = new Set<string>();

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
    for (const name of this.#ended) {
      if (!told.some((other) => other.name === name)) this.#ended.delete(name);
    }
    this.#keep(told.filter(({ name }) => !this.#ended.has(name)));
  }

  /**
   * What a terminal on it is attached to. They are told after our own sessions; until then tmux
   * itself says whether it is there, as a page that comes back asks at once.
   */
  tmux(name: string): { readonly name: string; readonly ours: false } {
    if (this.#told && !this.#has(name)) throw GONE();
    return { name, ours: false };
  }

  /** The page has asked whether somebody means it. */
  async end(name: string): Promise<void> {
    if (!this.#has(name)) throw GONE();
    await this.#env.end(name);
    this.#ended.add(name);
    this.#keep(this.#list.filter((other) => other.name !== name));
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
