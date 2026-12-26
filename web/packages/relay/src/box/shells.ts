// What the probe has told of the shells that live here: where each is, what runs in it, and how the
// lol goes that somebody runs in one.
import type { SessionState } from '@web/protocol';
import type { Front } from './probe';
import { type Said, Told } from './told';

export class Shells {
  readonly #fronts = new Map<string, Front>();
  readonly #says = new Told();
  /** Those a lol was begun in while this relay looked. */
  readonly #begun = new Set<string>();

  front(id: string, { dir, runs }: Front): void {
    this.#fronts.set(id, { dir: dir ?? this.#fronts.get(id)?.dir ?? null, runs });
    if (runs === 'lol') return;
    this.#says.hear(id, null, 0);
    this.#begun.add(id);
  }

  says(id: string, state: SessionState, began: number): void {
    if (this.#fronts.get(id)?.runs === 'lol')
      this.#says.hear(id, state, began, this.#begun.has(id));
  }

  of(id: string): { readonly front: Front | undefined; readonly said: Said | undefined } {
    return { front: this.#fronts.get(id), said: this.#says.of(id) };
  }

  seen(id: string): void {
    this.#says.seen(id);
  }

  drop(id: string): void {
    this.#fronts.delete(id);
    this.#says.hear(id, null, 0);
    this.#begun.delete(id);
  }
}
