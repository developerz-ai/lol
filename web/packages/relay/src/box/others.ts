// The sessions of the user's own tmux on one box: started by hand, by an editor, by another tool.
// The page shows them, types into them and closes them; nothing else is done to them.
import type { Session } from '@web/protocol';
import { refuse } from '../problem';
import type { Other } from './probe';
import { Told } from './told';
import { otherName, viewOfOther } from './view';

export interface OthersEnv {
  readonly box: string;
  home(): string;
  changed(session: Session): void;
  gone(id: string): void;
  /** Ends the one with this name that began then, and no other. */
  end(name: string, began: number): Promise<unknown>;
}

const GONE = () => refuse('not_found', 'This tmux session is not there any more.');

export class Others {
  readonly #env: OthersEnv;
  #list: readonly Other[] = [];
  readonly #says = new Told();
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
    const isEnded = ({ name, began }: Other): boolean => this.#ended.get(name) === began;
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

  /** `false`: the session is none of theirs. */
  seen(id: string): boolean {
    const name = otherName(id.slice(id.indexOf('.') + 1));
    const other = this.#list.find((each) => each.name === name);
    if (other !== undefined && this.#says.seen(other.name)) this.#env.changed(this.#view(other));
    return name !== null;
  }

  /**
   * The page has asked whether somebody means it, and says which one that was: an editor may have
   * begun another one under the same name since, with work in it.
   */
  async end(name: string, startedAt: number | undefined): Promise<void> {
    const other = this.#list.find((each) => each.name === name);
    if (other === undefined) throw GONE();
    if (other.began !== startedAt) {
      throw refuse('not_ours', 'Another terminal has this name by now. It was left alone.');
    }
    await this.#env.end(name, other.began);
    this.#ended.set(name, other.began);
    this.#keep(this.#list.filter((each) => each.name !== name || each.began !== other.began));
  }

  #has(name: string): boolean {
    return this.#list.some((other) => other.name === name);
  }

  #view(other: Other): Session {
    return viewOfOther(other, this.#env.box, this.#env.home(), this.#says.of(other.name));
  }

  #keep(next: readonly Other[]): void {
    const before = this.#list;
    this.#list = next;
    const was = new Map(before.map((other) => [other.name, other.began]));
    for (const { name, says, began } of next) {
      // Another one by the same name: what the one before it said is not of this one.
      if (was.get(name) !== began) this.#says.hear(name, null, 0);
      this.#says.hear(name, says, began, was.get(name) === began);
    }
    for (const other of next) this.#env.changed(this.#view(other));
    for (const other of before) {
      if (this.#has(other.name)) continue;
      this.#says.hear(other.name, null, 0);
      this.#env.gone(this.#view(other).id);
    }
  }
}
