// Why the process of a session went: the server was restarted, memory ran out, or nobody knows.
import type { SeenSession } from './probe';

/** Why a session is gone after a kill, by what the kernel said of it (`capped` of the probe). */
const OOM_WORDS: Readonly<Record<'true' | 'false' | 'null', string>> = {
  true: 'It used all the memory that one task may have here.',
  false: 'The server ran out of memory.',
  null: 'Memory ran out, for it or for the whole server.',
};
/** A session that ends this soon after the kernel killed something for memory died of that. */
const OOM_MS = 2 * 60_000;

export class Fate {
  #bootedAt = 0;
  #oom = { at: Number.NEGATIVE_INFINITY, words: '' };

  /** Since when the server runs has been told. */
  get known(): boolean {
    return this.#bootedAt !== 0;
  }

  /** The clock of the box, to the second: two readings of it differ by a little. */
  up(seconds: number): void {
    this.#bootedAt = Date.now() - seconds * 1000;
  }

  oom(capped: boolean | null): void {
    this.#oom = { at: Date.now(), words: OOM_WORDS[`${capped}`] };
  }

  /** In a sentence. */
  cause(seen: SeenSession): string {
    const last = seen.state === null ? seen.meta.created : seen.state.changed_at * 1000;
    if (last < this.#bootedAt) return 'The server was restarted.';
    if (Date.now() - this.#oom.at < OOM_MS) return this.#oom.words;
    return 'lol was cut off in the middle of its work.';
  }
}
