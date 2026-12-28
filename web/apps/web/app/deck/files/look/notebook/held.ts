// The pictures that a notebook holds itself: letters in its JSON, drawn as a file beside it would be,
// with the same measures and only when one comes near.
import { dataIn, dataType } from '../data';
import { because } from '../errors';
import { Lane } from '../lane';
import type { Wanted } from '../markdown/pictures';
import { type Bytes, Source } from '../source';
import { type Loose, looseIn, textIn } from './book';

const DRAWING = 'image/svg+xml';
/** The first that is there; each of them is told by its first bytes as well. */
const TYPES = ['image/png', 'image/jpeg', 'image/gif', 'image/webp', DRAWING] as const;

/** Its bytes are made when they are asked for the first time. */
class Held extends Source {
  #bytes: Bytes | undefined;

  constructor(
    private readonly bytesOf: () => Bytes,
    signal: AbortSignal,
  ) {
    const why = { code: 'not_found', message: 'It is no file of the server.' } as const;
    super('', { read: async () => ({ why }), lane: new Lane(), signal });
  }
  #all(): Bytes {
    this.#bytes ??= this.bytesOf();
    return this.#bytes;
  }
  override async size(): Promise<number> {
    return this.#all().length;
  }
  override async head(): Promise<Bytes> {
    return this.#all();
  }
  override async read(at: number, length: number): Promise<Bytes> {
    return this.#all().slice(at, at + length);
  }
}

type Picture = Omit<Wanted, 'words'>;

/** One at an address that holds it: `data:image/png;base64,…`. */
export const pictureAtData = (address: string, signal: AbortSignal): Picture => ({
  from: new Held(() => dataIn(address), signal),
  isDrawing: dataType(address) === DRAWING,
});

/** A cell can show one a thousand times: it is looked for and decoded once. */
const known = new WeakMap<Loose, Picture | undefined>();

/**
 * One that a cell of Markdown brings with it: `attachment:a%20plot.png`. One that is not there is a
 * picture as well, which cannot be shown: its address is as long as somebody likes.
 */
export const attachmentAt = (
  attachments: Loose,
  address: string,
  signal: AbortSignal,
): Picture | undefined => {
  const name = /^attachment:(.*)$/i.exec(address)?.[1];
  if (name === undefined) return undefined;
  let decoded = name;
  try {
    decoded = decodeURIComponent(name);
  } catch {
    // A `%` that is only one.
  }
  const data = looseIn(attachments[name] ?? attachments[decoded]);
  if (!known.has(data)) known.set(data, pictureIn(data, signal));
  const missing = (): never => {
    throw because('missing', { name: decoded });
  };
  return known.get(data) ?? { from: new Held(missing, signal), isDrawing: false };
};

/** The best of those that say the same in other types; `type` is the one it was taken from. */
export const pictureIn = (
  data: Loose,
  signal: AbortSignal,
): (Picture & { readonly type: string }) | undefined => {
  for (const type of TYPES) {
    const text = textIn(data[type]);
    if (text.trim() === '') continue;
    // A drawing stands there as its text.
    const picture = text.includes('<')
      ? {
          from: new Held(() => new TextEncoder().encode(text), signal),
          isDrawing: type === DRAWING,
        }
      : pictureAtData(`data:${type};base64,${text}`, signal);
    return { ...picture, type };
  }
  return undefined;
};
