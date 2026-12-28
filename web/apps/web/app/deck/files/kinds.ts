// What a file is, by its name: the sign before it in the tree, and how its text is coloured.
// Languages are letters, as people write them; everything else has an icon of the kit.
import { iconArchive } from '@ultimat3/ui/icons/archive';
import { iconBookOpenText } from '@ultimat3/ui/icons/book-open-text';
import { iconBraces } from '@ultimat3/ui/icons/braces';
import { iconCodeXml } from '@ultimat3/ui/icons/code-xml';
import { iconContainer } from '@ultimat3/ui/icons/container';
import { iconDatabase } from '@ultimat3/ui/icons/database';
import { iconFile } from '@ultimat3/ui/icons/file';
import { iconFileText } from '@ultimat3/ui/icons/file-text';
import { iconFilm } from '@ultimat3/ui/icons/film';
import { iconGitBranch } from '@ultimat3/ui/icons/git-branch';
import { iconHammer } from '@ultimat3/ui/icons/hammer';
import { iconImage } from '@ultimat3/ui/icons/image';
import { iconLock } from '@ultimat3/ui/icons/lock';
import { iconMusic } from '@ultimat3/ui/icons/music';
import { iconPackage } from '@ultimat3/ui/icons/package';
import { iconPalette } from '@ultimat3/ui/icons/palette';
import { iconSettings2 } from '@ultimat3/ui/icons/settings-2';
import { iconTable2 } from '@ultimat3/ui/icons/table-2';
import { iconTerminal } from '@ultimat3/ui/icons/terminal';
import { iconType } from '@ultimat3/ui/icons/type';
import type { LanguageName } from './languages';

export type Tint = 'blue' | 'green' | 'orange' | 'purple' | 'teal' | 'grey';

export interface Kind {
  readonly sign: string | typeof iconFile;
  readonly tint: Tint;
  readonly language?: LanguageName;
}

const kind = (sign: Kind['sign'], tint: Tint, language?: LanguageName): Kind =>
  language === undefined ? { sign, tint } : { sign, tint, language };

const PLAIN = kind(iconFile, 'grey');
const WORDS = kind(iconFileText, 'grey');
const SETTINGS = kind(iconSettings2, 'grey', 'settings');
const LOCKED = kind(iconLock, 'grey', 'settings');
const SHELL = kind(iconTerminal, 'green', 'shell');
const GIT = kind(iconGitBranch, 'orange', 'settings');
const READ_FIRST = kind(iconBookOpenText, 'blue', 'markdown');
const PACKAGE = kind(iconPackage, 'orange', 'json');
const DOCKER = kind(iconContainer, 'blue', 'docker');
const COMPOSE = kind(iconContainer, 'blue', 'settings');
const BUILD = kind(iconHammer, 'orange', 'make');
const CMAKE = kind(iconHammer, 'blue', 'cmake');
const RUBY = kind('RB', 'orange', 'ruby');

/** By the whole name, in small letters. */
const NAMES: Readonly<Record<string, Kind>> = {
  dockerfile: DOCKER,
  containerfile: DOCKER,
  '.dockerignore': COMPOSE,
  makefile: BUILD,
  gnumakefile: BUILD,
  justfile: BUILD,
  'cmakelists.txt': CMAKE,
  rakefile: RUBY,
  gemfile: RUBY,
  'gemfile.lock': LOCKED,
  'config.ru': RUBY,
  'package.json': PACKAGE,
  'cargo.toml': kind(iconPackage, 'orange', 'settings'),
  'cargo.lock': LOCKED,
  'go.mod': kind(iconPackage, 'teal', 'go'),
  'go.sum': LOCKED,
  'bun.lock': kind(iconLock, 'grey', 'json'),
  'package-lock.json': kind(iconLock, 'grey', 'json'),
  'pnpm-lock.yaml': LOCKED,
  'yarn.lock': LOCKED,
  'uv.lock': LOCKED,
  'poetry.lock': LOCKED,
  '.gitignore': GIT,
  '.gitattributes': GIT,
  '.gitmodules': GIT,
  license: WORDS,
  codeowners: GIT,
};

const EXTENSIONS: readonly (readonly [string, Kind])[] = [
  ['ts mts cts typescript', kind('TS', 'blue', 'script')],
  ['tsx', kind('TSX', 'blue', 'script')],
  ['js mjs cjs javascript node bun deno', kind('JS', 'orange', 'script')],
  ['jsx', kind('JSX', 'orange', 'script')],
  ['py pyi python', kind('PY', 'blue', 'python')],
  ['rb rake gemspec ruby', RUBY],
  ['erb haml slim', kind('RB', 'orange', 'markup')],
  ['go golang', kind('GO', 'teal', 'go')],
  ['rs rust', kind('RS', 'orange', 'rust')],
  ['c', kind('C', 'blue', 'c')],
  ['h hpp hh hxx', kind('H', 'purple', 'c')],
  ['cpp cc cxx c++ ipp', kind('C++', 'blue', 'c')],
  ['m mm', kind('M', 'blue', 'c')],
  ['java', kind('J', 'orange', 'curly')],
  ['kt kts kotlin', kind('KT', 'purple', 'curly')],
  ['cs csharp', kind('C#', 'purple', 'curly')],
  ['swift', kind('SW', 'orange', 'curly')],
  ['scala sc', kind('SC', 'orange', 'curly')],
  ['dart', kind('DT', 'teal', 'curly')],
  ['groovy gradle', kind('GR', 'teal', 'curly')],
  ['zig', kind('ZIG', 'orange', 'rust')],
  ['php', kind('PHP', 'purple', 'php')],
  ['lua', kind('LUA', 'blue', 'lua')],
  ['ex exs elixir', kind('EX', 'purple', 'elixir')],
  ['vue', kind('V', 'green', 'markup')],
  ['svelte', kind('S', 'orange', 'markup')],
  ['astro', kind('A', 'purple', 'markup')],
  ['html htm xhtml', kind(iconCodeXml, 'orange', 'markup')],
  ['xml xsl plist csproj', kind(iconCodeXml, 'grey', 'markup')],
  ['css', kind(iconPalette, 'blue', 'style')],
  ['scss sass less', kind(iconPalette, 'purple', 'style')],
  ['json jsonc json5 jsonl map', kind(iconBraces, 'orange', 'json')],
  ['yml yaml toml ini conf cfg properties env editorconfig npmrc service', SETTINGS],
  ['md mdx markdown mdown mkd', kind(iconFileText, 'blue', 'markdown')],
  ['ipynb', kind(iconBookOpenText, 'orange', 'json')],
  ['txt log rst adoc', WORDS],
  ['sh bash zsh fish shell console bashrc zshrc profile awk', SHELL],
  ['sql', kind(iconDatabase, 'teal', 'sql')],
  ['db db3 sqlite sqlite3', kind(iconDatabase, 'teal')],
  ['graphql gql proto', kind(iconBraces, 'purple', 'graph')],
  ['tf tfvars hcl nix', kind(iconSettings2, 'purple', 'graph')],
  ['prisma', kind(iconDatabase, 'purple', 'graph')],
  ['dockerfile', DOCKER],
  ['mk makefile', BUILD],
  ['cmake', CMAKE],
  ['diff patch', kind(iconGitBranch, 'orange', 'diff')],
  ['csv tsv', kind(iconTable2, 'green')],
  ['xls xlsx xlsm ods', kind(iconTable2, 'green')],
  ['svg', kind(iconImage, 'purple', 'markup')],
  ['png jpg jpeg gif webp avif ico bmp', kind(iconImage, 'purple')],
  ['pdf', kind('PDF', 'orange')],
  ['doc docx docm dotx', kind('W', 'blue')],
  ['glb gltf stl obj ply', kind('3D', 'teal')],
  ['mp4 m4v webm mov ogv', kind(iconFilm, 'purple')],
  ['mp3 wav ogg oga opus m4a aac flac', kind(iconMusic, 'purple')],
  ['ttf otf woff woff2', kind(iconType, 'purple')],
  ['zip gz tgz xz zst bz2 tar 7z rar jar war whl vsix', kind(iconArchive, 'orange')],
  ['pem key crt pub', kind(iconLock, 'orange')],
  ['lock', LOCKED],
];

const byExtension = new Map(
  EXTENSIONS.flatMap(([all, each]) => all.split(' ').map((extension) => [extension, each])),
);

export const kindOf = (name: string): Kind => {
  const low = name.toLowerCase();
  // `constructor` is a name a file can have, and one every object has.
  const known = Object.hasOwn(NAMES, low) ? NAMES[low] : undefined;
  if (known !== undefined) return known;
  if (low.startsWith('readme')) return READ_FIRST;
  if (low.startsWith('dockerfile.')) return DOCKER;
  if (/^(?:docker-)?compose\..*ya?ml$/.test(low)) return COMPOSE;
  if (low.startsWith('.env')) return SETTINGS;
  return byExtension.get(low.slice(low.lastIndexOf('.') + 1)) ?? PLAIN;
};

/** `#!/usr/bin/env -S bun run`, `#!/usr/bin/python3 -u`: what runs it, without its version. */
const runnerOf = (line: string): string => {
  const words = line.slice(2).trim().split(/\s+/);
  const names = words.map((word) => word.slice(word.lastIndexOf('/') + 1));
  const runner = names.find((name) => name !== 'env' && !/^-|=/.test(name)) ?? '';
  return runner.replace(/[\d.]+$/, '');
};

/** A program without an ending says on its first line what runs it. */
export const languageIn = (name: string, text: string): LanguageName | undefined => {
  const { language } = kindOf(name);
  if (language !== undefined || !text.startsWith('#!')) return language;
  const runner = runnerOf(text.slice(0, 200).split('\n', 1)[0] ?? '');
  return byExtension.get(runner)?.language;
};
