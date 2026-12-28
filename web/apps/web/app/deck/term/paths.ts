// The paths in a line of a terminal: where each one stands, and which line of the file it names. Only
// letters are looked at here; whether there is such a file is asked of the server (`path-links.ts`).
// What may be something else is left alone: a word that turns into a link by mistake is in the way
// each time one points at it, and a path that was missed is where it was before.
import { ENDINGS as LOOKS } from '../files/look/looks';

export interface PathSpan {
  /** In letters of the line, `end` behind the last one; the number of the line is part of it. */
  readonly start: number;
  readonly end: number;
  readonly path: string;
  /** Without git's `a/` or `b/`, for when there is no such folder. */
  readonly or?: string | undefined;
  readonly line?: number;
  readonly column?: number;
}

/** A letter of a name. No `=`, `,`, `:`, quote or bracket: those stand around a path. */
const LETTER = String.raw`[\p{L}\p{N}\p{M}_.@+~$\-]`;
/** `[id]` and `(shop)` are folders of a web app; elsewhere a bracket stands around something. */
const PART = String.raw`(?:\([\w.\-]+\)(?=\/)|(?:\[[\w.\[\]\-]+\]|${LETTER})+)`;
/** Behind one of these it is the rest of something: an address, a pattern, what was cut off. */
const BEFORE = String.raw`(?<![\p{L}\p{N}\p{M}_.@+~$\-\/\\:*{}%#?&…])`;
const PATH = new RegExp(
  String.raw`${BEFORE}(?:file:\/\/(?=\/))?\/?${LETTER}+(?:\/${PART})*\/?`,
  'gu',
);
/** Goes on as a pattern, an escape, or was cut off. */
const NO_END = /^[*{}\\%…=]/u;
const ADDRESS = /\b(?!file:)[a-z][a-z\d+.-]*:\/\/[^\s"'<>`]+/gi;

/** `:42`, `:42:5`, `:42-50`, `(42,5)`, `#L42`. */
const AT =
  /^(?::(\d+)(?:[:.](\d+))?(?:-\d+)?(?![\p{L}\p{N}_/])|\((\d+)(?:,\s?(\d+))?\)|#L(\d+)(?:C(\d+))?(?:-L?\d+)?)/u;
/** `", line 42`, ` on line 42`, `:line 42`: read, and not part of the link. */
const AT_WORDS = /^["'`)]?(?:,| on|:)? ?line (\d+)/;
/** One with a space in it counts: from its root, or with a line behind it. */
const QUOTED = /(["'`])((?:(?!\1).)*)\1/g;
/** Of a line; a program may write one without an end. */
export const MOST_LETTERS = 8192;

const words = (text: string): ReadonlySet<string> => new Set(text.split(' '));
/** Of a file that is named without its folder. Not `map`, `key` or `env`: code is full of those. */
const ENDINGS = words(
  `ts mts cts tsx js mjs cjs jsx py pyi rb erb rake gemspec go rs c h cc cpp cxx hh hpp hxx ipp mm java kt kts cs csproj sln swift scala dart groovy gradle zig php lua ex exs erl hs ml nim jl vue svelte astro html htm xml css scss sass less json jsonc json5 jsonl yml yaml toml ini conf cfg properties md mdx markdown txt log rst adoc sh bash zsh fish ps1 bat awk sql graphql gql proto tf tfvars hcl nix prisma mk cmake diff patch svg pdf xz zst wasm lock snap ${LOOKS.table} ${LOOKS.notebook} ${LOOKS.database} ${LOOKS.archive} ${LOOKS.font} ${LOOKS.image}`,
);
/** Without an ending they count beside a line. */
const NAMES = words(
  'makefile gnumakefile justfile dockerfile containerfile rakefile gemfile procfile jenkinsfile vagrantfile caddyfile .env .gitignore .gitattributes .dockerignore .editorconfig .npmrc .bashrc .zshrc .profile',
);
/** `text/html` and its like. */
const MEDIA = words('application audio font image message model multipart text video');

const endingOf = (name: string): string => /[^.]\.(\p{L}\w*)$/u.exec(name)?.[1] ?? '';
const isKnown = (name: string): boolean => ENDINGS.has(endingOf(name).toLowerCase());
const hasLetters = (part: string): boolean => /\p{L}{2}/u.test(part);

/** Dots that end nothing: a range of git, `...` before what was cut off. A route is `[...slug]`. */
const hasRange = (part: string): boolean =>
  part !== '..' && part.replaceAll('[...', '').includes('..');

/** Whether that is a path and nothing else, for all one can tell from its letters. */
const isPath = (path: string, at: Pick<PathSpan, 'line' | 'column'>): boolean => {
  const parts = path.split('/').filter((part) => part !== '');
  const name = parts.at(-1) ?? '';
  if (path.startsWith('-') || parts.some(hasRange) || parts.every((part) => /^[.~]+$/.test(part))) {
    return false;
  }
  const known = isKnown(name);
  if (!path.includes('/')) {
    // `localhost:4300`, `10:42:07` and `example.com:443` are none.
    const isNamed =
      NAMES.has(name.toLowerCase()) || (endingOf(name) !== '' && at.column !== undefined);
    return known || (at.line !== undefined && isNamed);
  }
  if (known || /^(?:~|\.{1,2})\//.test(path)) return true;
  if (!parts.some(hasLetters)) return false;
  if (at.line !== undefined && hasLetters(name)) return true;
  // `/goal` is a command of lol, `/v1/models` may as well be a path.
  if (path.startsWith('/')) return parts.length > 1;
  if (path.endsWith('/')) return name.length > 1;
  const isMedia = parts.length === 2 && MEDIA.has(parts[0] ?? '');
  if (endingOf(name).length > 1 && parts.length > 1) return !isMedia;
  // Not `and/or`, not `origin/main`, not a date.
  return parts.length > 1 && (path.startsWith('.') || parts.filter(hasLetters).length > 2);
};

const lineIn = (text: string): Pick<PathSpan, 'line' | 'column'> & { readonly length: number } => {
  const found = AT.exec(text);
  const [whole = '', a, b, c, d, e, f] = found ?? [];
  const line = a ?? c ?? e ?? AT_WORDS.exec(text)?.[1];
  const column = b ?? d ?? f;
  return {
    length: whole.length,
    ...(line === undefined ? {} : { line: Number(line) }),
    ...(column === undefined ? {} : { column: Number(column) }),
  };
};

const spanOf = (
  start: number,
  end: number,
  path: string,
  { length, ...at }: ReturnType<typeof lineIn>,
): PathSpan => ({ start, end: end + length, path, ...at });

/** Only here git puts a letter before each path; elsewhere it is a folder. */
const DIFF = /^[^\p{L}\p{N}+-]*(?:diff --git|---|\+\+\+|Binary files) /u;

const quotedIn = (text: string): readonly PathSpan[] =>
  [...text.matchAll(QUOTED)].flatMap(({ index, 2: path = '' }) => {
    if (!path.includes(' ')) return [];
    const start = index + 1;
    const at = lineIn(text.slice(start + path.length));
    const isRooted = /^(?:~|\.{1,2})?\//.test(path) && !/\s(?:~|\.{1,2})?\//.test(path);
    const counts = at.line === undefined ? isRooted && isKnown(path) : isKnown(path);
    return counts ? [spanOf(start, start + path.length, path, { ...at, length: 0 })] : [];
  });

/** All paths in it, from left to right. */
export const pathsIn = (line: string): readonly PathSpan[] => {
  const text = line.slice(0, MOST_LETTERS);
  const quoted = quotedIn(text);
  const taken = [
    ...quoted,
    ...[...text.matchAll(ADDRESS)].map(({ index, 0: all }) => ({
      start: index,
      end: index + all.length,
    })),
  ];
  const found = [...text.matchAll(PATH)].flatMap(({ index, 0: all }): readonly PathSpan[] => {
    if (taken.some(({ start, end }) => index >= start && index < end)) return [];
    if (NO_END.test(text.slice(index + all.length))) return [];
    // The end of a sentence.
    const whole = all.replace(/(?<=[^/.])\.+$/, '');
    const isCut = whole !== all;
    const at = isCut ? { length: 0 } : lineIn(text.slice(index + all.length));
    // `@src/a.ts` is how one names a file to an agent, `@types/node` a package.
    const lead = whole.startsWith('@') ? 1 : (/^file:\/\//.exec(whole)?.[0].length ?? 0);
    const path = whole.slice(lead);
    if (whole.startsWith('@') && !isKnown(path)) return [];
    // `console.log(…)`
    const isCall = !path.includes('/') && at.length === 0 && text[index + all.length] === '(';
    if (isCall || !isPath(path, at)) return [];
    const start = index + (lead === 1 ? 1 : 0);
    return [spanOf(start, index + whole.length, path, at)];
  });
  const all = [...quoted, ...found].toSorted((a, b) => a.start - b.start);
  if (!DIFF.test(text)) return all;
  return all.map((span) => ({ ...span, or: /^[abciow]\/(.+)$/s.exec(span.path)?.[1] }));
};
