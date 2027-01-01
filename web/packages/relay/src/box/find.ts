// Files of a box that are looked for: whether a path that somebody printed is there, all names under
// a folder, and the lines in those files that have a text.
import {
  type FileNames,
  type FoundLine,
  type FoundLines,
  type FoundPath,
  MOST_LINES,
  MOST_NAMES,
} from '@web/protocol';
import { refuse } from '../problem';
import { checked, failed, named, type Runs, runner } from './refusal';
import script from './scripts/find.sh' with { type: 'text' };

/** All names of a folder together, where they are not too many before. */
const NAMES = 4 * 1024 * 1024;
/** All lines that were found, with the names of their files. */
const LINES = 2 * 1024 * 1024;
/** Of these some are of files that turn out to be no text. */
const MOST_ROWS = MOST_LINES + 200;

/** What is looked for in the lines: `Input<'files.search'>` without where. */
export interface Wanted {
  readonly text: string;
  readonly isCase?: boolean | undefined;
  readonly isWord?: boolean | undefined;
  readonly isPattern?: boolean | undefined;
}

export interface Find {
  find(dirs: readonly string[], paths: readonly string[]): Promise<readonly (FoundPath | null)[]>;
  names(dir: string): Promise<FileNames>;
  search(dir: string, wanted: Wanted): Promise<FoundLines>;
}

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

/** The pattern for it that rg, grep and this file read in the same way. */
export const patternOf = ({ text, isWord, isPattern }: Wanted): string => {
  if (isPattern) return isWord ? `\\b(?:${text})\\b` : text;
  const plain = text.replace(/[\\.+*?()|[\]{}^$]/g, '\\$&');
  if (!isWord) return plain;
  // Beside a sign that is in no word there is no edge of one.
  const [first, last] = [/^[\p{L}\p{N}_]/u, /[\p{L}\p{N}_]$/u].map((edge) => edge.test(text));
  return `${first ? '\\b' : ''}${plain}${last ? '\\b' : ''}`;
};

/** What stands before the first find is put aside here, and all of it but its end left out. */
const BEFORE = 100;
/** By bytes: a line can be anything. The names are of what `find.sh` puts in the place of a find. */
const forRg = (pattern: string): string =>
  `(?:^(?:(?P<before>(?-u:.){0,${BEFORE}}?)|(?-u:.)*?(?P<near>(?-u:.){${BEFORE}})))?(?P<find>${pattern})`;
const forGrep = (pattern: string): string =>
  `^(?:.{0,${BEFORE}}?|.*?\\K.{${BEFORE}})(?:${pattern}).{0,200}`;

/** rg says it of a file that has a NUL behind what was found: it is no text then. */
const NO_TEXT =
  /^(?:Binary file )?(\.\/.*?)(?:: binary file)? matches \(found "[^"\n]*" byte around offset \d+\)\n/s;
/** How much of a line rg tells: so many letters, of one that has more bytes than that. */
const WIDE = 300;
const CUT = / \[\.\.\. (?:\d+ more match(?:es)?|omitted end of long line)\]$/;

interface Shown {
  readonly text: string;
  readonly at: FoundLine['at'];
}

/** A line with marks in it: what was cut is put as `…`, and the marks become numbers. */
const readMarks = (line: string): Shown => {
  const whole = Buffer.byteLength(line) > WIDE ? line.replace(CUT, '') : line;
  const isCut = whole !== line && [...whole].length >= WIDE;
  const [before = '', ...parts] = whole.split('\u0002');
  const [first = '', near = ''] = before.split('\u0001');
  // Half a letter where it was cut.
  let text = near === '' ? first : `…${near.replace(/^\ufffd+/, '')}`;
  const at: (readonly [number, number])[] = [];
  for (const part of parts) {
    const [find = '', ...rest] = part.split('\u0003');
    if (find !== '') at.push([text.length, text.length + find.length]);
    text += find + rest.join('').replaceAll('\u0001', '');
  }
  return { text: isCut ? `${text.replace(/\ufffd+$/, '')}…` : text, at };
};

/** A line without marks, as grep tells it: a plain text is found in it again. */
const readPlain = (text: string, wanted: Wanted): Shown => {
  if (wanted.isPattern) return { text, at: [] };
  const finds = text.matchAll(new RegExp(patternOf(wanted), wanted.isCase ? 'gu' : 'giu'));
  return { text, at: [...finds].map(({ index, 0: find }) => [index, index + find.length]) };
};

/** `./<name>\0<line>:<text>\n`: what stands before a NUL is a line of one and the name of the next. */
export const readRows = (out: string, wanted: Wanted): FoundLines => {
  const isLate = out.endsWith('\0/');
  const [first = '', ...parts] = (isLate ? out.slice(0, -2) : out).split('\0');
  const lines: FoundLine[] = [];
  const noText = new Set<string>();
  let name = '';
  const next = (said: string): void => {
    name = said;
    for (let is = NO_TEXT.exec(name); is !== null; is = NO_TEXT.exec(name)) {
      noText.add((is[1] ?? '').slice(2));
      name = name.slice(is[0].length);
    }
  };
  next(first);
  for (const part of parts) {
    const [, line, said = '', rest = ''] = /^(\d+):([^\n]*)\n(.*)$/s.exec(part) ?? [];
    if (line === undefined) break; // cut in the middle
    const text = said.replace(/\r$/, '');
    const shown = text.includes('\u0002') ? readMarks(text) : readPlain(text, wanted);
    lines.push({ name: name.slice(2), line: Number(line), ...shown });
    next(rest);
  }
  const found = lines.filter((line) => !noText.has(line.name));
  const isCut = lines.length >= MOST_ROWS || Buffer.byteLength(out) >= LINES;
  return { lines: found.slice(0, MOST_LINES), more: isLate || isCut || found.length > MOST_LINES };
};

/** The last line of what a tool says, without its own name. */
const reasonIn = (said: string): string =>
  /^(?:error|\w+): (.+)$/m.exec(said.slice(Math.max(0, said.lastIndexOf('\nerror: '))))?.[1] ??
  said;

export const findOf = (line: Runs): Find => {
  const run = runner(line, script);
  return {
    find: async (dirs, paths) => {
      const args = ['find', String(dirs.length), ...dirs.map(checked), ...paths.map(named)];
      return paths.length === 0
        ? []
        : readFound((await run(args, { max: 1024 * 1024 })).split('\0'));
    },
    names: async (dir) => {
      const args = ['names', checked(dir), String(MOST_NAMES + 1), String(NAMES)];
      const out = await run(args, { max: NAMES + 2 });
      // The last one is empty, cut in two, or the word that time was up.
      const parts = out.split('\0').slice(0, -1);
      const isLate = out.endsWith('\0/');
      if (isLate) parts.pop();
      const names = parts.filter((name) => name !== '');
      const more = isLate || names.length > MOST_NAMES || Buffer.byteLength(out) >= NAMES;
      return { names: names.slice(0, MOST_NAMES), more };
    },
    search: async (dir, wanted) => {
      const pattern = patternOf(wanted);
      const ways = [pattern, forRg(pattern), forGrep(pattern), wanted.isCase ? '-s' : '-i'];
      const ran = await line.run(script, {
        args: ['search', checked(dir), ...ways, String(MOST_ROWS), String(LINES)],
        max: LINES + 1024,
      });
      if (ran.code === 16) throw refuse('invalid', `This is no pattern: ${reasonIn(ran.err)}.`);
      if (ran.code !== 0) throw failed(ran);
      return readRows(ran.out, wanted);
    },
  };
};
