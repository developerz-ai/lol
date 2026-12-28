// The files of a box, for a look and a small change from the page: what a folder holds, what git
// sees changed there, and one file of text.
import {
  type ChangedFile,
  type ChangedFiles,
  type FileList,
  type FileNames,
  type FoundPath,
  MAX_FILE_BYTES,
  MOST_NAMES,
} from '@web/protocol';
import { refuse } from '../problem';
import { bytesOf, type ReadBytes } from './bytes';
import { MAX_PATH } from './read';
import script from './scripts/files.sh' with { type: 'text' };
import type { Line, Ran } from './ssh/line';

/** Names shown at most. */
const MOST = 2000;
const MOST_CHANGED = 1000;
/** Names of 255 bytes each, and what stands beside them. */
const ANSWER = 1024 * 1024;
/** All names of a folder together, where they are not too many before. */
const NAMES = 4 * 1024 * 1024;

export interface Files {
  list(dir: string): Promise<FileList>;
  changed(dir: string): Promise<ChangedFiles>;
  find(dirs: readonly string[], paths: readonly string[]): Promise<readonly (FoundPath | null)[]>;
  names(dir: string): Promise<FileNames>;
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

const failed = (ran: Ran): ReturnType<typeof refuse> => {
  switch (ran.code) {
    case 3:
      return refuse('not_found', 'It is not there any more.');
    case 4:
      return refuse('not_allowed', 'You may not do this there with the user you sign in as.');
    case 6:
      return refuse('too_big', `This shows files of up to ${MAX_FILE_BYTES / 1024} KB.`);
    case 11:
      return refuse(
        'changed',
        'The file has changed on the server meanwhile, so nothing was saved.',
        'Copy your text, open the file again and put it in there.',
      );
    default:
      return /no space left/i.test(ran.err)
        ? refuse('disk_full', 'The disk of the server is full.')
        : refuse('box_failed', ran.err || 'The files could not be read there.');
  }
};

const noText = (): ReturnType<typeof refuse> =>
  refuse('not_text', 'This is no text, so it cannot be shown or saved here.');

/** Nothing in it that ends an argument. */
const named = (path: string): string => {
  if (path === '' || path.includes('\0') || path.length > MAX_PATH) {
    throw refuse('invalid', 'This is no path on a server.');
  }
  return path;
};
/** Absolute, too. */
const checked = (path: string): string => named(path.startsWith('/') ? path : '');

const byName = new Intl.Collator('en', { numeric: true, sensitivity: 'base' });

/** Of the two marks the first is what a commit would take, the second what is in the folder. */
const stateOf = (mark: string): ChangedFile['state'] => {
  if (mark === 'DD') return 'gone';
  // Two branches that do not agree: the file is there, with both in it or one of them.
  if (mark.includes('U') || mark === 'AA') return 'changed';
  if (mark.endsWith('D') || mark === 'D ') return 'gone';
  return mark === '??' || mark.startsWith('A') ? 'new' : 'changed';
};

/** `XY <path>`, and after one that was renamed the name it had. */
const readStatus = (root: string, parts: readonly string[]): readonly ChangedFile[] => {
  const out: ChangedFile[] = [];
  for (let at = 0; at < parts.length; at += 1) {
    const [, mark = '', path = ''] = /^(..) (.+)$/s.exec(parts[at] ?? '') ?? [];
    if (path === '') continue;
    if (/[RC]/.test(mark)) at += 1;
    if (path.endsWith('/')) continue; // a repo in the repo, which git does not look into
    out.push({ path: `${root === '/' ? '' : root}/${path}`, name: path, state: stateOf(mark) });
  }
  return out;
};

/** For each path `<f or d><path>` and its root, or an empty part where there is none. */
const readFound = (parts: readonly string[]): readonly (FoundPath | null)[] => {
  const out: (FoundPath | null)[] = [];
  for (let at = 0; at < parts.length - 1; at += 1) {
    const found = parts[at] ?? '';
    if (found === '') {
      out.push(null);
      continue;
    }
    at += 1;
    const kind = found.startsWith('d') ? 'dir' : 'file';
    out.push({ path: found.slice(1), kind, root: parts[at] ?? '/' });
  }
  return out;
};

export const filesOf = (line: Pick<Line, 'run'>): Files => {
  const run = async (args: readonly string[], input?: Uint8Array, max = ANSWER): Promise<Ran> => {
    const ran = await line.run(script, { args, max, ...(input === undefined ? {} : { input }) });
    if (ran.code !== 0) throw failed(ran);
    return ran;
  };
  return {
    bytes: bytesOf(line),
    async list(dir) {
      const { out } = await run(['list', checked(dir)]);
      const [at = dir, ...rest] = out.split('\0');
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
    async changed(dir) {
      const [root = '', ...parts] = (await run(['changed', checked(dir)])).out.split('\0');
      const files = root === '' ? [] : readStatus(root, parts);
      return { files: files.slice(0, MOST_CHANGED), more: parts.length > MOST_CHANGED };
    },
    async find(dirs, paths) {
      const args = ['find', String(dirs.length), ...dirs.map(checked), ...paths.map(named)];
      return paths.length === 0 ? [] : readFound((await run(args)).out.split('\0'));
    },
    async names(dir) {
      const args = ['names', checked(dir), String(MOST_NAMES + 1), String(NAMES)];
      const { out } = await run(args, undefined, NAMES + 2);
      // The last one is empty, cut in two, or the word that time was up.
      const parts = out.split('\0').slice(0, -1);
      const isLate = out.endsWith('\0/');
      if (isLate) parts.pop();
      // A file that a merge left open is in git's list three times.
      const names = [...new Set(parts)].filter((name) => name !== '');
      const more = isLate || names.length > MOST_NAMES || Buffer.byteLength(out) >= NAMES;
      return { names: names.slice(0, MOST_NAMES), more };
    },
    async read(path) {
      const { out } = await run(
        ['read', checked(path), String(MAX_FILE_BYTES)],
        undefined,
        MAX_FILE_BYTES * 2,
      );
      const [stamp = '', packed = ''] = out.split('\n');
      try {
        const text = new TextDecoder('utf-8', { fatal: true, ignoreBOM: true }).decode(
          Buffer.from(packed, 'base64'),
        );
        if (!text.includes('\0')) return { text, stamp };
      } catch {
        // Bytes that are no text: said below, as for one with a NUL.
      }
      throw noText();
    },
    async write(path, text, stamp) {
      const bytes = new TextEncoder().encode(text);
      if (text.includes('\0')) throw noText();
      if (bytes.length > MAX_FILE_BYTES) throw failed({ code: 6, out: '', err: '' });
      const { out } = await run(['write', checked(path), stamp, String(bytes.length)], bytes);
      const [now = '', ...written] = out.split('\n');
      return { stamp: now, path: written.join('\n') };
    },
  };
};
