// Text from someone else (a CI log, a review comment) printed to the operator's terminal: every
// escape sequence and control character goes, so that text can never move the cursor, retitle
// the window, write a hyperlink or the clipboard (OSC 52), or hide a line.

// OSC (ESC ] … BEL or ESC \), then CSI (ESC [ … final), then any other two-byte ESC sequence, and
// the 8-bit CSI.
const SEQUENCES =
  // biome-ignore lint/suspicious/noControlCharactersInRegex: escape sequences are what it drops
  /\x1b\][^\x07\x1b]*(?:\x07|\x1b\\)?|\x1b\[[0-9;?:<=>!]*[ -/]*[@-~]|\x1b[ -~]?|\x9b[0-9;?]*[ -/]*[@-~]/g;
// C0 but tab, DEL, C1: shown escaped, never sent.
// biome-ignore lint/suspicious/noControlCharactersInRegex: control characters are what it escapes
const CONTROLS = /[\x00-\x08\x0a-\x1f\x7f-\x9f]/g;

/** A word for a POSIX shell: pasted, a path with metacharacters stays one argument. */
export const shq = (word: string): string => `'${word.replaceAll("'", "'\\''")}'`;

/** One line, safe to print: escape sequences dropped, other controls (newline too) as \xNN. */
export const printable = (text: string): string =>
  text
    .replace(SEQUENCES, '')
    .replace(CONTROLS, (c) => `\\x${c.charCodeAt(0).toString(16).padStart(2, '0')}`);
