// What git knows of the files of a box: what is changed since the last commit, what that one has of
// a file, and that one back in its place.
import {
  type ChangedFile,
  type ChangedFiles,
  MAX_FILE_BYTES,
  type Millis,
  type Repo,
} from '@web/protocol';
import { checked, exact, type Runs, runner, textIn } from './refusal';
import script from './scripts/git.sh' with { type: 'text' };

const MOST_CHANGED = 1000;
/** Of a renamed file git tells both names; and there are some lines about the branch. */
const MOST_PARTS = 2 * (MOST_CHANGED + 1) + 8;
/** New files whose lines are counted, all together. Of one it is what the page shows as text. */
const COUNTED = 8 * 1024 * 1024;
/** Each name stands there three times, and is seldom longer than 255 bytes. */
const ANSWER = 4 * 1024 * 1024;

export interface Git {
  changed(dir: string): Promise<ChangedFiles>;
  /** `null` where the last commit has none of that name. */
  before(path: string): Promise<{ readonly text: string | null }>;
  /**
   * Refused with `changed` when it is not as somebody has `seen` it: the stamp of its text, the `at`
   * of `changed`, or `null` for one that is gone. A text that is staged and nowhere else goes only when
   * `isStagedToo`.
   */
  restore(path: string, seen: string | number | null, isStagedToo?: boolean): Promise<void>;
}

type Lines = readonly [added: number, removed: number];
type Draft = Omit<ChangedFile, 'path' | 'added' | 'removed' | 'at'> & {
  /** Its lines are not to be told: git counts them of one half of it. */
  readonly isUncounted?: true;
};

/** Of the two marks the first is what a commit would take, the second what is in the folder. */
const stateOf = (marks: string): ChangedFile['state'] => {
  if (marks.endsWith('D') || marks === 'D.') return 'gone';
  return /^[AC]|A$/.test(marks) ? 'new' : 'changed';
};

/** One entry of `git status --porcelain=v2`; `was`: the part after it. */
const readEntry = (part: string, was: string): Draft | null => {
  if (part.startsWith('? ')) {
    // A repository in the repository ends in a slash: git does not look into it.
    return part.endsWith('/') ? null : { name: part.slice(2), state: 'new' };
  }
  const [, inFolder, unsettled] = /^u .. \S+ (?:\S+ ){3}(\S+) (?:\S+ ){3}(.+)$/s.exec(part) ?? [];
  if (unsettled !== undefined) {
    // The file is there, with both in it or one of them, or somebody has deleted it.
    const state = /^0+$/.test(inFolder ?? '') ? 'gone' : 'changed';
    // The texts of both are in git's list still, and of one that is gone nowhere else that is seen.
    const apart = state === 'gone' ? ({ isStagedApart: true } as const) : {};
    return { name: unsettled, state, isConflict: true, ...apart };
  }
  // The rights and the text: of the last commit, and staged. Of the folder there are only the rights.
  const [, marks = '', kind, asWas, asStaged, text, staged, rest = ''] =
    /^[12] (..) (.)\S* (\S+) (\S+) \S+ (\S+) (\S+) (.+)$/s.exec(part) ?? [];
  if (rest === '') return null;
  const isStaged = asWas !== asStaged || text !== staged;
  const more =
    // Another repository in this one: its lines are not lines of a file.
    kind === 'S'
      ? ({ isUncounted: true } as const)
      : isStaged && !marks.endsWith('.')
        ? ({ isStagedApart: true } as const)
        : {};
  const state = stateOf(marks);
  if (part.startsWith('1')) return { name: rest, state, ...more };
  const name = rest.slice(rest.indexOf(' ') + 1);
  if (marks.startsWith('C')) return { name, state, ...more };
  // Renamed and then deleted: what is missing is the file of the last commit.
  return state === 'gone' ? { name: was, state } : { name, state, was, ...more };
};

const readEntries = (parts: readonly string[]): readonly Draft[] => {
  const out = new Map<string, Draft>();
  for (let at = 0; at < parts.length; at += 1) {
    const part = parts[at] ?? '';
    const entry = readEntry(part, parts[at + 1] ?? '');
    if (part.startsWith('2 ')) at += 1;
    if (entry === null) continue;
    const before = out.get(entry.name);
    if (before === undefined) out.set(entry.name, entry);
    // Taken out of git and still there, or there again: git says both, and it is one file.
    else if (before.state === 'gone' && entry.state === 'new') {
      out.set(entry.name, { name: entry.name, state: 'changed', isUncounted: true });
    }
  }
  return [...out.values()];
};

const readRepo = (root: string, parts: readonly string[]): Repo => {
  const said = new Map(
    parts.flatMap((part) => {
      const [, name, value] = /^# branch\.(\S+) (.*)$/s.exec(part) ?? [];
      return name === undefined ? [] : [[name, value ?? ''] as const];
    }),
  );
  const [oid = '(initial)', head = '(detached)'] = [said.get('oid'), said.get('head')];
  // Without this line the branch it goes by is gone there, or was never there.
  const [, ahead, behind] = /^\+(\d+) -(\d+)$/.exec(said.get('ab') ?? '') ?? [];
  return {
    root,
    branch: head === '(detached)' ? null : head,
    commit: oid === '(initial)' ? null : oid.slice(0, 7),
    upstream: ahead === undefined ? null : (said.get('upstream') ?? null),
    ahead: Number(ahead ?? 0),
    behind: Number(behind ?? 0),
  };
};

interface There {
  readonly size: number;
  readonly at: Millis;
  readonly isDir: boolean;
}

/** `<size> <seconds>.<milliseconds> <its rights, with its kind before them> ./<name>`. */
const readThere = (parts: readonly string[]): ReadonlyMap<string, There> =>
  new Map(
    parts.flatMap((part) => {
      const [, size, seconds, millis, kind, name] =
        /^(\d+) (\d+)\.(\d{3}) (.)\S* \.\/(.+)$/s.exec(part) ?? [];
      if (name === undefined) return [];
      const at = Number(`${seconds}${millis}`);
      return [[name, { size: Number(size), at, isDir: kind === 'd' }] as const];
    }),
  );

/** `<added>\t<removed>\t<name>`, of a renamed one no name and then both. `-`: that is no text. */
const readLines = (parts: readonly string[]): ReadonlyMap<string, Lines | null> => {
  const out = new Map<string, Lines | null>();
  for (let at = 0; at < parts.length; at += 1) {
    const [, added, removed, name] = /^(\d+|-)\t(\d+|-)\t(.*)$/s.exec(parts[at] ?? '') ?? [];
    if (name === undefined) continue;
    if (name === '') at += 2;
    const isText = added !== '-' && removed !== '-';
    out.set(name || (parts[at] ?? ''), isText ? [Number(added), Number(removed)] : null);
  }
  return out;
};

/** `./<name>\0<lines>\n`: what stands before a NUL is the count of one and the name of the next. */
const readCounts = (parts: readonly string[]): ReadonlyMap<string, number> => {
  const out = new Map<string, number>();
  let name = parts[0] ?? '';
  for (const part of parts.slice(1)) {
    const [, count, next] = /^(\d+)\n(.*)$/s.exec(part) ?? [];
    if (count === undefined) break; // time was up in the middle of it
    out.set(name.slice(2), Number(count));
    name = next ?? '';
  }
  return out;
};

/** The answer of `changed`: each part of it ends with a NUL, each list of them with an empty one. */
export const readChanged = (out: string): ChangedFiles => {
  const [root = '', ...parts] = out.split('\0');
  if (root === '') return { files: [], more: false };
  const next = (): readonly string[] => {
    const end = parts.indexOf('');
    return parts.splice(0, end === -1 ? parts.length : end + 1);
  };
  const said = next();
  const there = readThere(next());
  const entries = readEntries(said).map((entry): Draft => {
    // git speaks of its own list too: taken out of that, and ignored, a file is not told as new. It is
    // there all the same, and nobody may take it for gone.
    const isThere = there.get(entry.name)?.isDir === false;
    if (entry.state !== 'gone' || !isThere) return entry;
    return { ...entry, state: 'changed', isUncounted: true };
  });
  const lines = readLines(next());
  const counts = readCounts(parts);

  const linesOf = ({ name, was, isUncounted }: Draft): Lines | null => {
    // Two names that are no UTF-8 can look the same here.
    if (isUncounted || name.includes('\ufffd')) return null;
    const count = counts.get(name);
    // Some text has at least one line: this is no text, or it is empty.
    if (count !== undefined) return count > 0 || there.get(name)?.size === 0 ? [count, 0] : null;
    const now = lines.get(name) ?? null;
    // So much is written anew that it is another file for `git diff`: it has one of each name.
    const before = was === undefined ? undefined : lines.get(was);
    return now === null || before === null
      ? null
      : [now[0] + (before?.[0] ?? 0), now[1] + (before?.[1] ?? 0)];
  };
  return {
    files: entries.slice(0, MOST_CHANGED).map((entry): ChangedFile => {
      const { isUncounted: _, ...file } = entry;
      const [count, time] = [linesOf(entry), there.get(entry.name)];
      return {
        path: `${root === '/' ? '' : root}/${entry.name}`,
        ...file,
        ...(count === null ? {} : { added: count[0], removed: count[1] }),
        ...(time === undefined || entry.state === 'gone' ? {} : { at: time.at }),
      };
    }),
    more: entries.length > MOST_CHANGED,
    repo: readRepo(root, said),
  };
};

export const gitOf = (line: Runs): Git => {
  const run = runner(line, script);
  return {
    changed: async (dir) => {
      const bounds = [MOST_PARTS, MAX_FILE_BYTES, COUNTED].map(String);
      return readChanged(await run(['changed', checked(dir), ...bounds], { max: ANSWER }));
    },
    before: async (path) => {
      const args = ['before', checked(path), String(MAX_FILE_BYTES)];
      // Two for one where a line was only its end, and all of it in base64.
      const out = await run(args, { max: MAX_FILE_BYTES * 3 });
      return { text: out === '' ? null : textIn(out.slice(1)) };
    },
    restore: async (path, seen, isStagedToo = false) => {
      const how = seen === null ? 'gone' : typeof seen === 'number' ? 'time' : 'text';
      const args = [exact(path), how, String(seen ?? ''), isStagedToo ? 'staged' : ''];
      await run(['restore', ...args]);
    },
  };
};
