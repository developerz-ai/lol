// How a bash script gets to a box: over the standard input of one fixed command. So nothing of it,
// a provider's key for example, stands in the process list there, and the user's login shell, be it
// bash, zsh or fish, only ever sees the fixed command.
import { refuse } from '../../problem';

/** Reads the script up to a NUL, runs it, and leaves the rest of the input to it. */
export const BOOT = `exec bash -c 'IFS= read -r -d "" s; eval "$s"'`;

/** What a login's own start-up files print comes before this line and is dropped. */
export const MARK = '\u0002lol\u0002\n';

/** `word` as one word of a shell command, whatever is in it. */
export const quote = (word: string): string => {
  if (word.includes('\0')) throw refuse('invalid', 'A NUL character cannot be used here.');
  return `'${word.replaceAll("'", `'\\''`)}'`;
};

/** The bytes to write to `BOOT`: `script` with `args` as `$1`, `$2`, … */
export const scriptBytes = (script: string, args: readonly string[] = []): string =>
  `set -- ${args.map(quote).join(' ')}\nprintf '\\002lol\\002\\n'\n${script}\n\0`;

/** A command line for a terminal, where the input belongs to the user: the script goes inline. */
export const ptyCommand = (script: string, args: readonly string[] = []): string => {
  const whole = Buffer.from(`set -- ${args.map(quote).join(' ')}\n${script}\n`).toString('base64');
  return `exec bash -c 'eval "$(printf %s ${whole} | base64 -d)"'`;
};

/** Passes on what comes after `MARK`. */
export const afterMark = (sink: (bytes: Buffer) => void): ((bytes: Buffer) => void) => {
  const mark = Buffer.from(MARK);
  let held: Buffer | null = Buffer.alloc(0);
  return (bytes) => {
    if (held === null) return sink(bytes);
    const all: Buffer = Buffer.concat([held, bytes]);
    const at = all.indexOf(mark);
    if (at === -1) {
      held = all.subarray(Math.max(0, all.length - mark.length + 1));
      return;
    }
    held = null;
    if (all.length > at + mark.length) sink(all.subarray(at + mark.length));
  };
};
