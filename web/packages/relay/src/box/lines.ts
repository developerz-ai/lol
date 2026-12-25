// Whole lines out of chunks of bytes, with the bytes they took: what follows a file must know where
// it is in it, and a character can be cut in two by a chunk.
const MAX_LINE = 8 * 1024 * 1024;
const NEWLINE = 10;

export interface Lines {
  /** The bytes of a line that has not ended yet. */
  readonly held: number;
  /** The whole lines that `bytes` completes, and how many bytes they are with their ends. */
  feed(bytes: Buffer): { readonly lines: readonly string[]; readonly bytes: number };
}

/** A line over `longest` bytes comes as an empty one, and is not kept while it grows. */
export const makeLines = (longest = MAX_LINE): Lines => {
  let parts: Buffer[] = [];
  let held = 0;
  return {
    get held() {
      return held;
    },
    feed: (bytes) => {
      const lines: string[] = [];
      let done = 0;
      let start = 0;
      for (;;) {
        const end = bytes.indexOf(NEWLINE, start);
        if (end === -1) break;
        const size = held + end - start;
        lines.push(
          size > longest
            ? ''
            : Buffer.concat([...parts, bytes.subarray(start, end)]).toString('utf8'),
        );
        done += size + 1;
        parts = [];
        held = 0;
        start = end + 1;
      }
      if (start < bytes.length) {
        const rest = bytes.subarray(start);
        held += rest.length;
        if (held <= longest) parts.push(rest);
        else parts = [];
      }
      return { lines, bytes: done };
    },
  };
};
