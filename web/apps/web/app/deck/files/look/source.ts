// The bytes of one file on a server, by the part: what a viewer reads. What comes is of one and the
// same file: when it is another by then, everything after that is refused.
import type { LookProps } from './contract';
import { because, codeIn, refused } from './errors';
import type { Lane } from './lane';

export type Bytes = Uint8Array<ArrayBuffer>;
/** Bytes that came, of so many. */
export type Progress = (got: number, of: number) => void;

/** With the size: what a file is stands in its first bytes, and a small one is there with them. */
const HEAD = 32 * 1024;
/** The connection comes back by itself: so often, and after so long, it is asked again. */
const TRIES = 5;
const AGAIN_MS = 1000;
const PASSES: ReadonlySet<string | undefined> = new Set(['interrupted', 'offline', 'busy']);
/** Of a file that is put together for a download: the browser may keep these outside of memory. */
const PIECE = 4 * 1024 * 1024;

/** A limit of ours, in round figures. */
const sizeOf = (bytes: number): string =>
  bytes < 1024 ** 2 ? `${bytes / 1024} KB` : `${Math.round(bytes / 1024 ** 2)} MB`;

const fromBase64 = (text: string): Bytes => {
  const native = Uint8Array as unknown as { fromBase64?: (text: string) => Bytes };
  return native.fromBase64?.(text) ?? Uint8Array.from(atob(text), (sign) => sign.charCodeAt(0));
};

/** `../b/./c.png` from the folder of `path`. */
export const besideOf = (path: string, relative: string): string => {
  const parts = path.split('/').slice(1, -1);
  for (const part of relative.split('/')) {
    if (part === '..') parts.pop();
    else if (part !== '.' && part !== '') parts.push(part);
  }
  return `/${parts.join('/')}`;
};

interface Head {
  readonly bytes: Bytes;
  readonly size: number;
  readonly stamp: string;
  readonly path?: string | undefined;
}

export interface SourceInput {
  readonly read: LookProps['read'];
  readonly lane: Lane;
  /** The window was closed, or shows something else: nothing more is asked for. */
  readonly signal: AbortSignal;
  readonly wait?: (ms: number) => Promise<unknown>;
}

export class Source {
  readonly name: string;
  #head: Promise<Head> | undefined;

  constructor(
    readonly path: string,
    private readonly input: SourceInput,
  ) {
    this.name = path.slice(path.lastIndexOf('/') + 1);
  }

  async size(): Promise<number> {
    return (await this.#first()).size;
  }

  /** Where it really is, when a link leads there: what a program keeps beside it is there too. */
  async real(): Promise<string> {
    return (await this.#first()).path ?? this.path;
  }

  /** Fails with `changed` when it is not the file any more whose first bytes came. */
  async hold(): Promise<void> {
    const { stamp } = await this.#first();
    await this.input.lane.run(() => this.#part(0, 0, stamp));
  }

  /** Its first bytes, 32 KB at most. */
  async head(): Promise<Bytes> {
    return (await this.#first()).bytes;
  }

  /** Fewer than were asked for where it ends. */
  async read(at: number, length: number): Promise<Bytes> {
    const { bytes, size, stamp } = await this.#first();
    const end = Math.min(size, at + length);
    if (end <= bytes.length) return bytes.slice(at, Math.max(at, end));
    const out = new Uint8Array(Math.max(0, end - at));
    let next = 0;
    const { lane } = this.input;
    const fill = async (): Promise<void> => {
      while (next < out.length) {
        await lane.run(async () => {
          const from = next;
          const part = Math.min(lane.part, out.length - from);
          if (part <= 0) return;
          next += part;
          try {
            const got = await lane.timed(part, () => this.#part(at + from, part, stamp));
            if (got.bytes.length !== part) throw because('changed');
            out.set(got.bytes, from);
          } catch (error) {
            // Nobody waits for the rest any more.
            next = out.length;
            throw error;
          }
        });
      }
    };
    await Promise.all([fill(), fill()]);
    return out;
  }

  /** All of it, when it is not larger than `most`. */
  async whole(most: number, onPart?: Progress): Promise<Bytes> {
    const size = await this.#within(most);
    const out = new Uint8Array(size);
    for (let at = 0; at < size; at += PIECE) {
      out.set(await this.read(at, PIECE), at);
      onPart?.(Math.min(size, at + PIECE), size);
    }
    return out;
  }

  /** The same for one that is only handed on, not looked into. */
  async blob(most: number, type: string, onPart?: Progress): Promise<Blob> {
    const size = await this.#within(most);
    const pieces: Blob[] = [];
    for (let at = 0; at < size; at += PIECE) {
      pieces.push(new Blob([await this.read(at, PIECE)]));
      onPart?.(Math.min(size, at + PIECE), size);
    }
    return new Blob(pieces, { type });
  }

  /** The file at this path from the folder of this one, over the same line. */
  beside(relative: string): Source {
    return this.at(besideOf(this.path, relative));
  }

  /** Another file of the same server. */
  at(path: string): Source {
    return new Source(path, this.input);
  }

  async #within(most: number): Promise<number> {
    const size = await this.size();
    if (size > most) throw because('tooBig', { most: sizeOf(most) });
    return size;
  }

  #first(): Promise<Head> {
    this.#head ??= this.input.lane.run(() =>
      this.input.lane.timed(HEAD, () => this.#part(0, HEAD)),
    );
    return this.#head;
  }

  async #part(at: number, length: number, stamp?: string): Promise<Head> {
    const { read, signal, wait = (ms) => new Promise((go) => setTimeout(go, ms)) } = this.input;
    for (let tried = 1; ; tried += 1) {
      signal.throwIfAborted();
      const got = await read(this.path, { at, length, ...(stamp === undefined ? {} : { stamp }) });
      signal.throwIfAborted();
      if (!('why' in got)) return { ...got, bytes: fromBase64(got.bytes) };
      const error = refused(got.why);
      const code = codeIn(error);
      if (code === 'changed') throw because('changed');
      // One that does not know the call says so in these words, before it looks at the path.
      if (code === 'invalid' && stamp === undefined) throw because('oldRelay');
      if (!PASSES.has(code) || tried === TRIES) throw error;
      await wait(AGAIN_MS * tried);
    }
  }
}
