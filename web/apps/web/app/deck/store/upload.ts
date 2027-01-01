// A file in parts, each its own request: a proxy cuts long ones, and a phone sends slowly.
import { MAX_UPLOAD_BYTES, type Problem, UPLOAD_PART_BYTES, type Uploaded } from '@web/protocol';
import type { Host } from './browser';
import { isRefusal, relayError } from './error';
import { uploaded } from './frames';

export type UploadCode = 'cancelled' | 'too_large' | 'unreachable' | 'bad_answer';

export interface UploadInput {
  /** `https://relay.example.com` */
  readonly address: string;
  /** What it is for, as the relay knows it: a session and a name, or a server and a path. */
  readonly to: Readonly<Record<string, string>>;
  readonly file: File;
  readonly token: () => Promise<string>;
  readonly host: Pick<Host, 'post' | 'later'>;
  readonly words: (code: UploadCode) => Problem;
  readonly onProgress?: ((sent: number) => void) | undefined;
  readonly signal?: AbortSignal | undefined;
}

/** A part that did not arrive is sent again this often: the relay writes it once. */
const TRIES = 4;
const PAUSE_MS = 700;

let running = 0;
/** A file is on its way from this page: what it is for hears of it only once it is there. */
export const isSending = (): boolean => running > 0;

export const upload = async (input: UploadInput): Promise<string> => {
  running += 1;
  try {
    return await sent(input);
  } finally {
    running -= 1;
  }
};

const sent = async (input: UploadInput): Promise<string> => {
  const { file, host, words, signal } = input;
  if (file.size > MAX_UPLOAD_BYTES) throw relayError(words('too_large'));
  const query = new URLSearchParams({ ...input.to, size: String(file.size) });

  const part = async (id: string | undefined, at: number): Promise<Uploaded> => {
    const url = new URL('/upload', input.address);
    url.search = query.toString();
    url.searchParams.set('at', String(at));
    if (id !== undefined) url.searchParams.set('id', id);
    const body = file.slice(at, at + UPLOAD_PART_BYTES);
    for (let tried = 1; ; tried += 1) {
      try {
        const said = uploaded(
          await host.post(url.href, { token: await input.token(), body, signal }),
        );
        // One that never gets further would be sent to for ever.
        if (said === undefined || (said.path === null && said.at <= at)) {
          throw relayError(words('bad_answer'));
        }
        return said;
      } catch (error) {
        if (signal?.aborted === true) throw relayError(words('cancelled'));
        if (isRefusal(error)) throw error;
        if (tried === TRIES) throw relayError(words('unreachable'));
      }
      await new Promise<void>((done) => void host.later(done, PAUSE_MS * tried));
    }
  };

  let said = await part(undefined, 0);
  input.onProgress?.(said.at);
  while (said.path === null) {
    said = await part(said.id, said.at);
    input.onProgress?.(said.at);
  }
  return said.path;
};
