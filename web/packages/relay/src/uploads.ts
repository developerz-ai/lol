// A file for a session, or for a folder of a server, in parts: the proxy before a relay limits how long one request may take,
// and a phone sends slowly. The parts go on to the box as they come, nothing is kept here.
import { MAX_UPLOAD_BYTES, type Millis, UPLOAD_PART_BYTES, type Uploaded } from '@web/protocol';
import { refuse } from './problem';

type Write = (body: ReadableStream<Uint8Array>) => Promise<{ readonly path: string }>;

interface Upload {
  readonly id: string;
  readonly member: string;
  readonly session: string;
  readonly size: number;
  readonly written: Promise<{ readonly path: string }>;
  readonly parts: WritableStreamDefaultWriter<Uint8Array>;
  at: number;
  used: Millis;
  busy: boolean;
  path: string | null;
}

export interface Part {
  readonly member: string;
  /** What it is for, which every part names: a session, or a path on a server. */
  readonly session: string;
  readonly size: number;
  readonly at: number;
  readonly id: string | null;
  readonly bytes: Uint8Array;
}

/** An upload nobody goes on with ends after this. */
export const UPLOAD_IDLE = 2 * 60_000;
export const UPLOADS_EACH = 4;
/** Parts read at once for one member: one of each file, and one that is sent again. */
export const PARTS_EACH = 2 * UPLOADS_EACH;

export class Uploads {
  private readonly open = new Map<string, Upload>();
  /** Parts that are being read, by member. */
  private readonly reading = new Map<string, number>();

  constructor(private readonly now: () => Millis) {}

  /** The body of one part, refused past its limit whatever its length header says. */
  async read(member: string, request: Request): Promise<Uint8Array> {
    const before = this.reading.get(member) ?? 0;
    if (before >= PARTS_EACH) throw refuse('too_many', 'Too many parts of files at once.');
    this.reading.set(member, before + 1);
    try {
      const bytes = await request.bytes();
      if (bytes.length <= UPLOAD_PART_BYTES) return bytes;
      throw refuse('too_large', `A part has at most ${UPLOAD_PART_BYTES} bytes.`);
    } finally {
      const left = (this.reading.get(member) ?? 1) - 1;
      if (left > 0) this.reading.set(member, left);
      else this.reading.delete(member);
    }
  }

  /** `write` is called with the first part: it sends the stream to the box. */
  async take(part: Part, write: Write): Promise<Uploaded> {
    const upload = part.id === null ? this.begin(part, write) : this.find(part);
    if (upload.busy) throw refuse('invalid', 'Parts of a file come one after the other.');
    // The answer to this part was lost and it came again: it is there already.
    const again =
      upload.path !== null || (part.bytes.length > 0 && part.at + part.bytes.length <= upload.at);
    if (!again && part.at !== upload.at) {
      throw refuse('invalid', `The next part starts at ${upload.at}.`);
    }
    if (again) return this.said(upload);
    if (upload.at + part.bytes.length > upload.size) {
      throw refuse('invalid', 'The file is longer than was said.');
    }
    upload.busy = true;
    try {
      // The box may give up in the middle: its reason wins over "the stream is closed".
      await Promise.race([upload.parts.write(part.bytes), upload.written.then(() => {})]);
      upload.at += part.bytes.length;
      upload.used = this.now();
      if (upload.at === upload.size) {
        await Promise.race([upload.parts.close(), upload.written]);
        upload.path = (await upload.written).path;
      }
      return this.said(upload);
    } catch (thrown) {
      this.end(upload);
      throw thrown;
    } finally {
      upload.busy = false;
    }
  }

  private said(upload: Upload): Uploaded {
    return { id: upload.id, at: upload.at, path: upload.path };
  }

  private begin(part: Part, write: Write): Upload {
    if (part.size > MAX_UPLOAD_BYTES) {
      throw refuse('too_large', `A file has at most ${MAX_UPLOAD_BYTES / 1024 / 1024} MB.`);
    }
    if (part.at !== 0) throw refuse('invalid', 'The first part starts at 0.');
    let mine = 0;
    for (const upload of this.open.values()) {
      if (upload.member === part.member && upload.path === null) mine += 1;
    }
    if (mine >= UPLOADS_EACH) {
      throw refuse('too_many', `At most ${UPLOADS_EACH} files at once.`, 'Wait for one to finish.');
    }
    const { readable, writable } = new TransformStream<Uint8Array, Uint8Array>();
    const written = write(readable);
    written.catch(() => {}); // told by the part that waits for it, or by the next one
    const upload: Upload = {
      id: crypto.randomUUID(),
      member: part.member,
      session: part.session,
      size: part.size,
      written,
      parts: writable.getWriter(),
      at: 0,
      used: this.now(),
      busy: false,
      path: null,
    };
    upload.parts.closed.catch(() => {}); // the same failure, seen from the other end
    this.open.set(upload.id, upload);
    return upload;
  }

  private find(part: Part): Upload {
    const upload = this.open.get(part.id ?? '');
    if (upload === undefined || upload.member !== part.member || upload.session !== part.session) {
      throw refuse('not_found', 'This upload is gone.', 'Send the file again.');
    }
    return upload;
  }

  private end(upload: Upload): void {
    this.open.delete(upload.id);
    if (upload.path === null) void upload.parts.abort('the upload ended').catch(() => {});
  }

  private endAll(which: (upload: Upload) => boolean): void {
    for (const upload of [...this.open.values()]) if (which(upload)) this.end(upload);
  }

  sweep(): void {
    this.endAll((upload) => !upload.busy && this.now() - upload.used > UPLOAD_IDLE);
  }

  endSession(session: string): void {
    this.endAll((upload) => upload.session === session);
  }

  endMember(member: string): void {
    this.endAll((upload) => upload.member === member);
  }
}
