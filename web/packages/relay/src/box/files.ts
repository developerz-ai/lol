// The files of a box, for a look and a small change from the page: what a folder holds, and one file
// of text. What git knows of them, what is looked for and what is made or deleted is beside this.
import { type FileList, MAX_FILE_BYTES } from '@web/protocol';
import { bytesOf, type ReadBytes } from './bytes';
import { type Edit, editOf } from './edit';
import { type Find, findOf } from './find';
import { type Git, gitOf } from './git';
import { checked, failed, noText, type Runs, runner, textIn } from './refusal';
import script from './scripts/files.sh' with { type: 'text' };

/** Names shown at most. */
const MOST = 2000;
/** Names of 255 bytes each, and what stands beside them. */
const ANSWER = 1024 * 1024;

export interface Files extends Edit, Find, Git {
  list(dir: string): Promise<FileList>;
  read(path: string): Promise<{ readonly text: string; readonly stamp: string }>;
  /** A part of it as it is, whatever it is. */
  readonly bytes: ReadBytes;
  /** Refused with `changed` when the file is no more what `stamp` was given for. */
  write(
    path: string,
    text: string,
    stamp: string,
  ): Promise<{ readonly stamp: string; readonly path?: string }>;
}

const byName = new Intl.Collator('en', { numeric: true, sensitivity: 'base' });

export const filesOf = (line: Runs, long: Runs = line): Files => {
  const run = runner(line, script, { max: ANSWER });
  return {
    ...editOf(line, long),
    ...findOf(line),
    ...gitOf(line),
    bytes: bytesOf(line),
    async list(dir) {
      const [at = dir, ...rest] = (await run(['list', checked(dir)])).split('\0');
      const all = rest.flatMap((each) => {
        const [, kind, size, name] = /^([df]) (\d+) (.+)$/s.exec(each) ?? [];
        if (name === undefined) return [];
        return [{ name, kind: kind === 'd' ? 'dir' : 'file', size: Number(size) } as const];
      });
      return {
        dir: at,
        entries: all
          .slice(0, MOST)
          .toSorted((a, b) => a.kind.localeCompare(b.kind) || byName.compare(a.name, b.name)),
        more: all.length > MOST,
      };
    },
    async read(path) {
      const out = await run(['read', checked(path), String(MAX_FILE_BYTES)]);
      const [stamp = '', packed = ''] = out.split('\n');
      return { text: textIn(packed), stamp };
    },
    async write(path, text, stamp) {
      const input = new TextEncoder().encode(text);
      if (text.includes('\0')) throw noText();
      if (input.length > MAX_FILE_BYTES) throw failed({ code: 6, out: '', err: '' });
      const args = ['write', checked(path), stamp, String(input.length)];
      const [now = '', ...written] = (await run(args, { input })).split('\n');
      return { stamp: now, path: written.join('\n') };
    },
  };
};
