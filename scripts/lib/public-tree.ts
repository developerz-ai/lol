// The public-tree rules: given files and their bytes, which rule each one breaks. Pure: the CLI
// (scripts/check-public-tree.ts) lists and reads the files, this module only judges them.
//
// A finding names the file and the rule, never the matched text: CI logs are public. The patterns
// are assembled from fragments, so neither this file nor its tests match themselves.

import { userInfo } from 'node:os';

export interface TreeEntry {
  readonly path: string;
  readonly content: Uint8Array | string;
  /** The content is the link's target string (scanned as text), not the file it points at. */
  readonly isSymlink?: boolean;
}

export const RULES = {
  home: "someone's home directory",
  scratch: 'agent scratch path',
  host: 'internal host on our own domain',
  repo: 'private repository',
  email: 'email address',
  key: 'private key',
  token: 'secret token',
  vendored: 'third-party source dir (use a vcpkg port)',
  binary: 'archive or binary library (vcpkg downloads deps)',
  word: 'private word',
  privatePath: 'home-relative path to private config',
  secretFile: 'secret-store file',
} as const;

const domain = 'developerz';
const owner = 'sebyx07';
const org = `${domain}-ai`;
const domainRe = `${domain}\\.ai`;
const orgsRe = `(${org}|${owner})`;

/** Public repositories the tree may name, as org/name (lowercase). */
export const PUBLIC_REPOS: ReadonlySet<string> = new Set([
  `${org}/lol`,
  `${org}/gold-standards-in-ai`,
  `${org}/mcp-ssh`,
  `${org}/mini`,
  `${org}/multi-ai-router`,
  `${org}/open-remote-ssh-tmux`,
  `${org}/claude-task-master`,
  `${org}/ai-task-master`,
  `${org}/ultimate`,
  `${org}/universal-lsp`,
  `${owner}/codegraph`,
]);

// Every text pattern runs over the whole file with the m flag: none of them can cross a newline
// except a negated class standing for "the line starts here", so this is grep's per-line match.
const homeRe = /(?:^|[^A-Za-z0-9_.-])(\/(?:home|Users)\/[A-Za-z0-9_.-]+)/gm;
const homeOkRe = /^\/(home|Users)\/(runner|user|app|you|me)$/;
const scratchRe = /\/tmp\/claude-[0-9]+\//;
const hostRe = new RegExp(`([a-z0-9-]+\\.)+${domainRe}(\\.[a-z0-9-]+)*`, 'gim');
/** The public ones: the site, the hub (docs/idea/19-web.md) and the docs of what it is built with. */
const hostOkRe = new RegExp(`^(www|lol|ultimate)\\.${domainRe}$`, 'i');
const repoRe = new RegExp(`(github\\.com/|^|[^A-Za-z0-9_./-])${orgsRe}/[A-Za-z0-9_.-]+`, 'gim');
const repoTailRe = new RegExp(`${orgsRe}/[a-z0-9_.-]+$`);
// A local part starts with a letter or digit: `+@pytest.mark.skip` in a diff fixture is no address.
// Nor is the n of an escaped line break: '\n@a.png'.
const emailRe = /(?<!\\)[A-Za-z0-9][A-Za-z0-9._%+-]*@[A-Za-z0-9.-]+\.[A-Za-z]{2,}/g;
const emailOkRe =
  /(@(example\.(com|org|net)|users\.noreply\.github\.com)|^no-?reply@[a-z0-9.-]+|^git@github\.com)$/;
/**
 * Reserved names (RFC 2606, RFC 6761) that can never be anyone's: example, example.com/.org/.net,
 * *.example, test, invalid, localhost and their subdomains. Security tests need hostile-looking
 * addresses on them; the scanner must not push anyone to delete such a test.
 */
const reservedHostRe = /(^|\.)(example(\.(com|org|net))?|test|invalid|localhost)$/i;
export const reservedHost = (host: string): boolean => reservedHostRe.test(host.replace(/\.$/, ''));
const b = 'BEGIN';
const keyRe = new RegExp(`-----${b} ([A-Z]+ )?PRIVATE KEY-----`);
const tokenRe =
  /(sk-ant-[A-Za-z0-9_-]{20,}|sk-proj-[A-Za-z0-9_-]{32,}|sk-[A-Za-z0-9]{32,}|gh[pousr]_[A-Za-z0-9]{36}|github_pat_[A-Za-z0-9_]{40,}|AKIA[0-9A-Z]{16}|xox[abprs]-[A-Za-z0-9-]{10,}|AIza[0-9A-Za-z_-]{35})/;
/** The one file there that every server has and that holds nothing secret. */
const publicSsh = (rest: string): boolean => /^authorized_keys[;,.:]?$/.test(rest);
// The ssh, aws, gnupg and config dot-dirs of a home (written ~, $HOME or ${HOME}, bare, quoted
// or JSON-escaped), config only outside a public tool's dir: a model's own text in an eval
// transcript once leaked one this way.
const privatePathRe =
  /(?:^|[^A-Za-z0-9_.~-])(?:~|(?:\\?")?\$(?:HOME|\{HOME\})(?:\\?")?)\/\.(ssh|aws|gnupg|config)\b(?:\/((?:[^\s/\\'"`)]|\\[^"])*))?/gm;
/** Config dirs of public tools the docs name (~/.config/<dir>), and <placeholders>. */
const PUBLIC_CONFIG_DIRS: ReadonlySet<string> = new Set(['opencode', 'lol', 'fish', 'agents']);
const publicConfig = (dir: string): boolean =>
  dir === '' || dir.startsWith('<') || PUBLIC_CONFIG_DIRS.has(dir);
// A secret store by name (secret or secrets, dot env, json, yaml or toml), as text or as a
// tracked file; not its .example, .sample or .template.
const secretFileRe =
  /(?:^|[^A-Za-z0-9_-])\.?secrets?\.(?:env|ya?ml|json|toml)(?![A-Za-z0-9_-]|\.(?:example|sample|template)\b)/m;
const vendoredPathRe = /(^|\/)(third_party|third-party|vendor|vendored)\//;
const binaryPathRe =
  /\.(tar|tgz|tar\.gz|tar\.xz|tar\.bz2|zip|7z|a|so|so\.[0-9.]+|o|dylib|dll|lib|jar)$/;

/** PUBLIC_TREE_PRIVATE_WORDS: comma- or newline-separated, trimmed, blanks dropped. */
export function parseWords(raw: string | undefined): string[] {
  return (raw ?? '')
    .split(/[,\n]/)
    .map((word) => word.trim())
    .filter((word) => word !== '');
}

/** Accounts every machine or CI image has: never anyone's name, and CI's paths are allowed. */
const GENERIC_LOGINS: ReadonlySet<string> = new Set([
  'runner',
  'root',
  'user',
  'app',
  'you',
  'me',
  'ubuntu',
  'admin',
  'node',
  'build',
  'builder',
  'ci',
  'dev',
  'test',
  'vagrant',
]);

/**
 * The local login as a private word for a run outside CI ($USER, else the OS account): the bare
 * name is the leak no path rule sees. It lives in this process only, never in a file. CI runs as
 * a generic account and reads its words from the PUBLIC_TREE_PRIVATE_WORDS secret instead.
 */
export function localLoginWords(
  env: Readonly<Record<string, string | undefined>>,
  osLogin: () => string = () => userInfo().username,
): string[] {
  if ((env['CI'] ?? '') !== '') return [];
  let login = env['USER'] ?? '';
  if (login === '') {
    try {
      login = osLogin();
    } catch {
      return []; // no passwd entry (a container's arbitrary uid): no name to leak
    }
  }
  login = login.trim();
  return login.length < 3 || GENERIC_LOGINS.has(login.toLowerCase()) ? [] : [login];
}

const latin1 = new TextDecoder('latin1');
const utf8 = new TextDecoder('utf-8');

function* matches(re: RegExp, text: string): Generator<RegExpExecArray> {
  re.lastIndex = 0;
  for (let m = re.exec(text); m !== null; m = re.exec(text)) yield m;
}

function privateRepo(match: string): boolean {
  const tail = repoTailRe.exec(match.toLowerCase());
  if (tail === null) return false;
  const repo = tail[0].replace(/\.git$/, '').replace(/\.$/, '');
  return !PUBLIC_REPOS.has(repo);
}

/** The text rules, the ones grep -I runs: they skip a binary file. */
function textRules(text: string, words: readonly string[]): string[] {
  const found: string[] = [];
  for (const m of matches(homeRe, text)) {
    if (!homeOkRe.test(m[1] ?? '')) {
      found.push(RULES.home);
      break;
    }
  }
  if (scratchRe.test(text)) found.push(RULES.scratch);
  for (const m of matches(privatePathRe, text)) {
    const rest = m[2] ?? '';
    if (!(m[1] === 'config' && publicConfig(rest)) && !(m[1] === 'ssh' && publicSsh(rest))) {
      found.push(RULES.privatePath);
      break;
    }
  }
  if (secretFileRe.test(text)) found.push(RULES.secretFile);
  for (const m of matches(hostRe, text)) {
    if (!hostOkRe.test(m[0]) && !reservedHost(m[0])) {
      found.push(RULES.host);
      break;
    }
  }
  for (const m of matches(repoRe, text)) {
    if (privateRepo(m[0])) {
      found.push(RULES.repo);
      break;
    }
  }
  for (const m of matches(emailRe, text)) {
    if (!emailOkRe.test(m[0]) && !reservedHost(m[0].slice(m[0].lastIndexOf('@') + 1))) {
      found.push(RULES.email);
      break;
    }
  }
  if (hasWord(text, words)) found.push(RULES.word);
  return found;
}

const hasWord = (text: string, words: readonly string[]): boolean => {
  if (words.length === 0) return false;
  const lower = text.toLowerCase();
  return words.some((word) => lower.includes(word.toLowerCase()));
};

const bytesOf = ({ content }: TreeEntry): Uint8Array =>
  typeof content === 'string' ? new TextEncoder().encode(content) : content;
/** grep -I: a NUL byte makes a file binary. A link target is a string, never binary. */
const isBinary = (entry: TreeEntry, bytes: Uint8Array): boolean =>
  entry.isSymlink !== true && bytes.includes(0);

/** Whether the text of an entry holds one of these words. */
export function names(entry: TreeEntry, words: readonly string[]): boolean {
  const bytes = bytesOf(entry);
  return words.length > 0 && !isBinary(entry, bytes) && hasWord(utf8.decode(bytes), words);
}

/** One entry's findings (`path: rule`). The scanner holds one file at a time, never the tree. */
export function scanEntry(entry: TreeEntry, words: readonly string[]): string[] {
  const rules: string[] = [];
  if (vendoredPathRe.test(entry.path)) rules.push(RULES.vendored);
  if (binaryPathRe.test(entry.path)) rules.push(RULES.binary);
  if (secretFileRe.test(entry.path)) rules.push(RULES.secretFile);
  const bytes = bytesOf(entry);
  if (!isBinary(entry, bytes)) rules.push(...textRules(utf8.decode(bytes), words));
  // grep -a: a binary fixture can carry a credential too. latin1 keeps every byte as one char.
  const raw = latin1.decode(bytes);
  if (keyRe.test(raw)) rules.push(RULES.key);
  if (tokenRe.test(raw)) rules.push(RULES.token);
  return [...new Set(rules)].map((rule) => `${entry.path}: ${rule}`);
}

/** Every finding as `path: rule`, sorted and unique. */
export function scanTree(entries: readonly TreeEntry[], words: readonly string[]): string[] {
  return [...new Set(entries.flatMap((e) => scanEntry(e, words)))].sort();
}
