// The bytes of a Parquet file as its reader asks for them, and what they unpack to, within bounds.
import { PackedTape } from '../../archive/packed';
import { because } from '../../errors';
import type { Bytes, Source } from '../../source';
import type { Stage } from '../../viewer';
import { Turns } from '../xlsx/turns';
import { unsnapped } from './snappy';

/** Over the line, for the rows of one file. */
const MOST_READ = 48 * 1024 * 1024;
/** Unpacked: of all that is kept to be shown, and of one page. */
const MOST_KEPT = 256 * 1024 * 1024;
const MOST_PAGE = 64 * 1024 * 1024;
/** What a page takes with nothing in it, and a stream: some 10 and 140 µs, as so many bytes do. */
const [LEAST_PAGE, LEAST_STREAM] = [256, 1024];

const NAMES = ['', 'Snappy', 'gzip', 'LZO', 'Brotli', 'LZ4', 'zstd', 'LZ4'];
export const PLAIN = 0;
const SNAPPY = 1;
/** What the browser is asked for; few have more than the first. */
const FORMATS: Readonly<Record<number, string>> = { 2: 'gzip', 4: 'brotli', 6: 'zstd' };

export const codecOf = (codec: number): string => NAMES[codec] ?? `#${codec}`;

export const isUnpacked = (codec: number): boolean => {
  const format = FORMATS[codec];
  if (format === undefined) return codec === PLAIN || codec === SNAPPY;
  try {
    return Boolean(new DecompressionStream(format as CompressionFormat));
  } catch {
    // This browser does not have it.
    return false;
  }
};

export class Reach {
  #from = 0;
  #held: Bytes = new Uint8Array(0);
  #read = 0;
  #gone = 0;
  /** That was when the last group of rows began. */
  #before = 0;
  #kept = 0;
  readonly #turns: Turns;

  /** `ahead`: so much is read at once, for what is asked for next as a rule stands right behind. */
  constructor(
    private readonly source: Source,
    private readonly stage: Pick<Stage, 'signal' | 'still'>,
    private readonly ahead: number,
  ) {
    this.#turns = new Turns(stage.still);
  }

  /** Before each page. */
  async turn(): Promise<void> {
    if (this.#gone > MOST_READ) throw because('tooBig', { most: '48 MB' });
    this.#gone += LEAST_PAGE;
    if (this.#turns.isDue) await this.#turns.take();
  }

  /** Whether there is room for another group of rows like the last one. */
  hasRoom(): boolean {
    const last = this.#gone - this.#before;
    this.#before = this.#gone;
    return this.#gone + last <= MOST_READ;
  }

  /** So much was gone through: many columns can say that they lie at one place, which is read once. */
  went(bytes: number): void {
    this.#gone += bytes;
  }

  async take(at: number, length: number): Promise<Bytes> {
    if (at < this.#from || at + length > this.#from + this.#held.length) {
      if (this.#read + length > MOST_READ) throw because('tooBig', { most: '48 MB' });
      this.#held = await this.stage.still(this.source.read(at, Math.max(length, this.ahead)));
      this.#from = at;
      this.#read += this.#held.length;
    }
    return this.#held.subarray(at - this.#from, at - this.#from + length);
  }

  /** `size`: how long it is then. */
  async unpack(packed: Bytes, codec: number, size: number): Promise<Bytes> {
    const kept = this.#kept + size;
    if (size > MOST_PAGE || kept > MOST_KEPT) throw because('tooBig', { most: '64 MB' });
    this.#kept = kept;
    if (codec === PLAIN) {
      if (packed.length !== size) throw because('broken');
      return packed;
    }
    // Of nothing at all some write nothing, which is no way to pack it.
    if (size === 0) return new Uint8Array(0);
    const format = FORMATS[codec];
    if (format === undefined) return unsnapped(packed, size);
    // Of a gzip there can be several, one behind the other.
    const { signal, still } = this.stage;
    const once = (async function* () {
      yield packed;
    })();
    // One more than there should be, to see that there is none.
    const most = size + 1;
    const tape = new PackedTape(once, { format: format as CompressionFormat, most, signal });
    try {
      const bytes = await still(tape.take(most));
      if (bytes.length !== size) throw because('broken');
      return bytes;
    } finally {
      this.went(tape.members * LEAST_STREAM);
      tape.close();
    }
  }
}
