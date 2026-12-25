// lol's `~/.lol/config.toml` on a box: the member's providers between two marks, and every other
// byte of the file as it was. A provider the user has written there by hand wins over ours of the
// same name, as TOML allows a table only once.
import { refuse } from '../problem';
import type { ProviderSecret } from './port';
import { fields } from './read';
import type { Line } from './ssh/line';

const OPEN = '# >>> lol on the web >>> written by your relay: change it there, not here';
const CLOSE = '# <<< lol on the web <<<';

/** `openrouter`, or `work.router`: a profile and a name in it. */
const NAME = /^[A-Za-z0-9_-]+(\.[A-Za-z0-9_-]+)?$/;
/** Two tables that are not providers: docs/idea/02-providers-and-profiles.md. */
const RESERVED = new Set(['search', 'fallback']);

const taken = (rest: string, name: string): boolean => {
  try {
    let at: unknown = Bun.TOML.parse(rest);
    for (const part of name.split('.')) at = fields(at)?.[part];
    // `[work]` with a provider of its own is a group for `[work.router]`, not that one.
    return fields(at)?.url !== undefined || fields(at)?.key !== undefined;
  } catch {
    // Not TOML to us: look for its head at least, as a table written twice breaks the file.
    const head = name.split('.').map((part) => `\\s*["']?${part}["']?\\s*`);
    return new RegExp(`^\\s*\\[${head.join('\\.')}\\]`, 'm').test(rest);
  }
};

const string = (text: string): string => {
  // biome-ignore lint/suspicious/noControlCharactersInRegex: that is what must not get into the file
  if (/[\u0000-\u001f\u007f]/.test(text)) {
    throw refuse('invalid', 'A provider has a line break or a control character in it.');
  }
  return `"${text.replaceAll('\\', '\\\\').replaceAll('"', '\\"')}"`;
};

const tableOf = ({ name, url, key, sort }: ProviderSecret): string => {
  if (!NAME.test(name) || RESERVED.has(name)) {
    throw refuse('invalid', `“${name}” cannot be the name of a provider.`);
  }
  // lol reads `$NAME` as a variable and `!…` as a command to run: a key is neither.
  if (key !== null && /^[$!]/.test(key)) throw refuse('invalid', `The key of ${name} is no key.`);
  return [
    `[${name}]`,
    `url = ${string(url)}`,
    ...(key === null ? [] : [`key = ${string(key)}`]),
    ...(sort === null ? [] : [`sort = ${string(sort)}`]),
  ].join('\n');
};

export interface NewConfig {
  readonly text: string;
  /** Names the user has written there themselves. */
  readonly theirs: readonly string[];
}

/** `text` with these providers between the marks. */
export const withProviders = (text: string, providers: readonly ProviderSecret[]): NewConfig => {
  const open = text.indexOf(OPEN);
  const close = open === -1 ? -1 : text.indexOf(CLOSE, open);
  const before = open === -1 ? text : text.slice(0, open);
  // Cut by hand: what follows the first mark may be theirs, so nothing of it is touched.
  if (open !== -1 && close === -1) {
    throw refuse(
      'config_cut',
      'The config.toml of lol there has our first mark but not the last one.',
      `Delete the line “${OPEN}” and what we wrote below it, then run the setup again.`,
    );
  }
  const after = open === -1 ? '' : text.slice(close + CLOSE.length).replace(/^\n/, '');
  const rest = `${before}\n${after}`;
  const theirs = providers.filter(({ name }) => taken(rest, name)).map(({ name }) => name);
  const ours = providers.filter(({ name }) => !theirs.includes(name));
  if (ours.length === 0) return { text: before.replace(/\n\n$/, '\n') + after, theirs };
  const block = [OPEN, ours.map(tableOf).join('\n\n'), CLOSE, ''].join('\n');
  const gap = before === '' || before.endsWith('\n\n') ? '' : before.endsWith('\n') ? '\n' : '\n\n';
  return { text: before + gap + block + after, theirs };
};

/** Prints the file; exit 0 also when there is none. */
const READ = `f=$HOME/.lol/config.toml
[[ ! -e $f ]] || cat "$f"`;

/** $1: the checksum of what was read. A symlink stays one: the file behind it is written. */
const WRITE = `umask 077
mkdir -p "$HOME/.lol" || exit 1
f=$HOME/.lol/config.toml
[[ -L $f ]] && { f=$(readlink -f "$f") || exit 1; }
new=$(mktemp "$f.XXXXXX") || exit 1
trap 'rm -f "$new"' EXIT
cat >"$new" || exit 1
[[ $(wc -c <"$new") == "$2" ]] || exit 1
was=$(cat "$f" 2>/dev/null | sha256sum)
[[ \${was%% *} == "$1" ]] || exit 9
[[ ! -e $f || -e $f.before-web ]] || cp -p "$f" "$f.before-web" || exit 1
mv -f "$new" "$f"`;

const sha256 = (text: string): string => new Bun.CryptoHasher('sha256').update(text).digest('hex');

/** Brings the file up to date; gives the names it left to the user. */
export const syncConfig = async (
  line: Pick<Line, 'run'>,
  providers: readonly ProviderSecret[],
): Promise<readonly string[]> => {
  for (let tries = 0; tries < 3; tries += 1) {
    const read = await line.run(READ, { max: 1024 * 1024 });
    if (read.code !== 0) throw refuse('box_failed', `config.toml of lol: ${read.err}`);
    const { text, theirs } = withProviders(read.out, providers);
    if (text === read.out) return theirs;
    const ran = await line.run(WRITE, {
      args: [sha256(read.out), String(Buffer.byteLength(text))],
      input: text,
    });
    if (ran.code === 0) return theirs;
    // 9: somebody wrote it in between, lol itself for example. Read it again.
    if (ran.code !== 9) throw refuse('box_failed', `config.toml of lol: ${ran.err}`);
  }
  throw refuse('busy', 'Something else keeps writing the config.toml of lol there.');
};
