// The password somebody gives with a new server, until they have said yes to its host key.
import type { OpenWith } from './port';

/** To look a key up takes a while. After that the password is asked for once more. */
const YES_WITHIN_MS = 10 * 60_000;

export class HeldPassword {
  #password: string | undefined;
  #timer: ReturnType<typeof setTimeout> | undefined;

  constructor(private readonly withinMs = YES_WITHIN_MS) {}

  /** What the next attempt goes with: its own password, or with a yes the one that waited for it. */
  with(given: OpenWith): OpenWith {
    const password = given.password ?? (given.accept === undefined ? undefined : this.#password);
    this.drop();
    if (password === undefined) return given;
    this.#password = password;
    this.#timer = setTimeout(() => this.drop(), this.withinMs);
    return { ...given, password };
  }

  drop(): void {
    clearTimeout(this.#timer);
    this.#password = undefined;
  }
}
