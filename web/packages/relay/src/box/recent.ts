// The folders something was started in on a box, for the next start: there also while it is away.
import type { Box } from '@web/protocol';
import type { Notes } from './port';

type Folders = NonNullable<Box['recent']>;

const NOTE = 'recent';
const MOST = 8;

export class Recent {
  #folders: Folders;

  constructor(private readonly notes: Notes) {
    this.#folders = JSON.parse(notes.get(NOTE) ?? '[]') as Folders;
  }

  /** The latest first. */
  list(): Folders {
    return this.#folders;
  }

  started(path: string, name: string): void {
    this.#keep([{ path, name }, ...this.#folders.filter((one) => one.path !== path)]);
  }

  /** It is not on the box any more. */
  gone(path: string): void {
    this.#keep(this.#folders.filter((one) => one.path !== path));
  }

  #keep(folders: Folders): void {
    this.#folders = folders.slice(0, MOST);
    this.notes.set(NOTE, JSON.stringify(this.#folders));
  }
}
