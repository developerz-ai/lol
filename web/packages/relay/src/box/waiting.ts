// What waits in the queue of a box, kept here as well: so it waits on when the server is installed
// anew, and when the relay starts anew before all of it is there again.
import type { Notes } from './port';
import { type Meta, readMeta } from './probe';
import { parse, text } from './read';

export interface Kept {
  readonly meta: Meta;
  /** Its first line, as lol reads it. */
  readonly line: string;
}

const QUEUE = 'queue.';
const ANEW = 'anew';

export class Waiting {
  constructor(private readonly notes: Notes) {}

  keep(id: string, kept: Kept): void {
    this.notes.set(QUEUE + id, JSON.stringify(kept));
  }

  /** It has begun, or is closed. */
  drop(id: string): void {
    this.notes.set(QUEUE + id, null);
  }

  get(id: string): Kept | null {
    const kept = parse(this.notes.get(QUEUE + id) ?? '');
    const meta = readMeta(kept?.meta);
    const line = text(kept?.line);
    return meta === null || line === null ? null : { meta, line };
  }

  all(): readonly (readonly [id: string, kept: Kept])[] {
    return this.notes.names(QUEUE).flatMap((name) => {
      const id = name.slice(QUEUE.length);
      const kept = this.get(id);
      return kept === null ? [] : [[id, kept] as const];
    });
  }

  /** The server was installed anew, and what waits is not on it yet. */
  get anew(): boolean {
    return this.notes.get(ANEW) !== null;
  }

  set anew(is: boolean) {
    this.notes.set(ANEW, is ? 'yes' : null);
  }
}
