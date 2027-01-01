// What a box is and where it stands. Both are kept in its notes, to be shown while it is away.
import type { Box, Facts } from '@web/protocol';
import { readFacts } from './facts';
import type { Notes } from './port';
import script from './scripts/country.sh' with { type: 'text' };
import type { Line } from './ssh/line';

const [FACTS, COUNTRY] = ['facts', 'country'];
const AGAIN_MS = 7 * 86_400_000;

interface Place {
  /** The address it had: at another one it is another place. */
  readonly host: string;
  readonly at: number;
  /** `null`: it could not tell. */
  readonly country: string | null;
}

export interface AboutOf {
  readonly line: Pick<Line, 'run'>;
  readonly notes: Notes;
  readonly host: () => string;
  readonly changed: () => void;
}

export class About {
  readonly #of: AboutOf;
  #facts: Facts | undefined;
  #isAsking = false;

  constructor(of: AboutOf) {
    this.#of = of;
    const facts = of.notes.get(FACTS);
    if (facts !== null) this.#facts = JSON.parse(facts) as Facts;
  }

  get facts(): Facts | undefined {
    return this.#facts;
  }

  #place(): Place | undefined {
    const note = this.#of.notes.get(COUNTRY);
    const place = note === null ? undefined : (JSON.parse(note) as Place);
    return place?.host === this.#of.host() ? place : undefined;
  }

  shown(): Pick<Box, 'facts' | 'country'> {
    const country = this.#place()?.country ?? null;
    return {
      ...(this.#facts === undefined ? {} : { facts: this.#facts }),
      ...(country === null ? {} : { country }),
    };
  }

  /** `isNow`: the connection it was begun on is still the one there is. */
  async learn(isNow: () => boolean): Promise<void> {
    const facts = await readFacts(this.#of.line);
    if (!isNow()) return;
    this.#facts = facts;
    this.#of.notes.set(FACTS, JSON.stringify(facts));
    this.#of.changed();
  }

  /** Asks the server for its country, once a week at most. Nothing waits for this. */
  async locate(): Promise<void> {
    const before = this.#place();
    if (this.#isAsking || Date.now() - (before?.at ?? 0) < AGAIN_MS) return;
    this.#isAsking = true;
    const host = this.#of.host();
    try {
      const { out } = await this.#of.line.run(script);
      const said = /^loc=([A-Z]{2})$/m.exec(out)?.[1];
      const country = said === undefined || said === 'XX' ? (before?.country ?? null) : said;
      const place: Place = { host, at: Date.now(), country };
      this.#of.notes.set(COUNTRY, JSON.stringify(place));
      this.#of.changed();
    } catch {
      // The connection went, which has been told. The next one asks again.
    } finally {
      this.#isAsking = false;
    }
  }
}
