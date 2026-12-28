// bin/check-public-tree: the public tree names nothing private and carries no third-party source.
// The rules live in lib/public-tree.ts; this lists what git holds or would add, reads it and reports.
//
//   bin/check-public-tree [--self-test]
//
// Exit codes: 0 clean · 1 a finding, or the self-test failed · 64 bad usage

import { lstatSync, readFileSync, readlinkSync, realpathSync } from 'node:fs';
import { join, resolve } from 'node:path';
import { flagBool, onlyFlags, parseArgs } from './lib/args';
import { type Runner, run } from './lib/exec';
import { EXIT, main, red, usage } from './lib/exit';
import {
  localLoginWords,
  names,
  parseWords,
  RULES,
  scanEntry,
  scanTree,
  type TreeEntry,
} from './lib/public-tree';

const HELP = `bin/check-public-tree [--self-test]

Fails when a file that git tracks, or that git add would take, names something private or carries third-party source: a home
directory, a home-relative path into private config, a secret-store file, an agent scratch path,
an internal host, a private repository, an email address, a private key, a secret token, a
vendored dir, an archive or binary library, or a private word: one from PUBLIC_TREE_PRIVATE_WORDS
(comma- or newline-separated; CI reads it from the Actions secret of that name) or, outside CI,
your own login. A finding names the file and the rule, never the matched text.

  --self-test   run the rules over built-in fixtures
  -h            this help

Exit codes: 0 clean · 1 a finding, or the self-test failed · 64 bad usage`;

const SELF = 'scripts/check-public-tree.ts';

interface Case {
  readonly want: readonly string[];
  readonly content: Uint8Array | string;
  readonly path?: string;
}

const domain = 'developerz';
const owner = 'sebyx07';
const b = 'BEGIN';

/** The self-test fixtures: the scan of one file holding content gives exactly want. */
export const CASES: readonly Case[] = [
  { want: [RULES.home], content: 'cd /ho' + 'me/someone/src' },
  { want: [], content: 'runs-on: /home/runner/work' },
  { want: [RULES.scratch], content: 'clones in /tmp/claude-' + '1001/s/x' },
  { want: [RULES.host], content: `url: https://mcp.${domain}.ai/v1` },
  { want: [], content: `see https://www.${domain}.ai and https://${domain}.ai/docs` },
  { want: [RULES.repo], content: `see ${domain}-ai/vault` },
  { want: [RULES.repo], content: `github.com/${owner}/secretthing` },
  { want: [], content: `github.com/${domain}-ai/lol and ${domain}-ai/gold-standards-in-ai` },
  { want: [RULES.email], content: 'mail jane' + '@corp.io' },
  { want: [], content: 'Co-Authored-By: Claude <noreply' + '@anthropic.com>, bob@example.com' },
  { want: [RULES.key], content: `-----${b} OPENSSH PRIVATE KEY-----` },
  { want: [RULES.token], content: `key = "sk-ant-api03-${'a'.repeat(30)}"` },
  { want: [RULES.token], content: `token: ghp_${'A'.repeat(36)}` },
  // Real binary files (a NUL byte): a text-only scan skips them, so keys and tokens read binary.
  {
    want: [RULES.token],
    content: new TextEncoder().encode(`bin\0ary ghp_${'B'.repeat(36)}`),
    path: 'fixtures/blob.bin',
  },
  {
    want: [RULES.key],
    content: new TextEncoder().encode(`der\0-----${b} RSA PRIVATE KEY-----`),
    path: 'fixtures/key.der',
  },
  { want: [], content: 'export OPENAI_API_KEY=sk-...' },
  { want: [RULES.word], content: '# runs on QUIMTEL' },
  { want: [], content: 'zorblax-io and quim' },
  { want: [RULES.privatePath], content: `cat ~/.${'ssh'}/id_ed25519` },
  { want: [RULES.privatePath], content: `source $HOME/.${'config'}/someone/env` },
  { want: [], content: `~/.${'config'}/opencode/AGENTS.md and ~/.${'config'}/<prog>.options` },
  { want: [RULES.secretFile], content: `source ~/tools/${'secr'}ets.env` },
  { want: [RULES.secretFile], content: 'X=1', path: `ops/${'secr'}ets.env` },
  { want: [], content: `cp ${'secr'}ets.env.example; write secret.txt` },
  { want: [RULES.vendored], content: 'int x;', path: 'third_party/isocline/src/isocline.c' },
  { want: [RULES.vendored], content: 'int x;', path: 'src/vendor/x.hpp' },
  { want: [RULES.binary], content: 'x', path: 'deps/boost.tar.gz' },
  { want: [RULES.binary], content: 'x', path: 'lib/libfoo.so.1.2' },
  {
    want: [],
    content: 'vcpkg_from_github(REPO daanx/isocline)',
    path: 'vcpkg-ports/isocline/portfile.cmake',
  },
  { want: [], content: 'int main() {}', path: 'src/lol/archive.cpp' },
];

const SELF_TEST_WORDS = ['quimtel', 'zorblax.io'];

/** The mismatches of the self-test, one line each; empty when every case passes. */
export function selfTest(): string[] {
  const entries = CASES.map((c, i) => ({
    path: `c${i + 1}/${c.path ?? 'case.md'}`,
    content: typeof c.content === 'string' ? `${c.content}\n` : c.content,
  }));
  const findings = scanTree(entries, SELF_TEST_WORDS);
  const fails: string[] = [];
  entries.forEach((entry, i) => {
    const prefix = `${entry.path}: `;
    const got = findings.filter((f) => f.startsWith(prefix)).map((f) => f.slice(prefix.length));
    const want = [...(CASES[i]?.want ?? [])].sort();
    if (got.join('|') !== want.join('|')) {
      fails.push(
        `check-public-tree self-test ${entry.path}: expected [${want.join('|')}], got [${got.join('|')}]`,
      );
    }
  });
  return fails;
}

/**
 * The files under root that git tracks or would add, one at a time: a new file is public with the
 * next commit, and a scan that skips it is green here and red in CI. Regular files by content, symlinks by target
 * string. Each is scanned and dropped before the next is read, so memory is one file, not the tree.
 */
async function* eachEntry(root: string, runner: Runner): AsyncGenerator<TreeEntry> {
  const top = await runner(['git', 'rev-parse', '--show-toplevel'], { cwd: root });
  if (top.code !== 0 || top.stdout.trim() !== root) {
    throw red("check-public-tree: git answers for another repository's tree");
  }
  const listed = await runner(['git', 'ls-files', '-z', '-co', '--exclude-standard'], {
    cwd: root,
  });
  if (listed.code !== 0)
    throw red(`check-public-tree: git ls-files failed: ${listed.stderr.trim()}`);
  for (const path of listed.stdout.split('\0')) {
    if (path === '') continue;
    const full = join(root, path);
    let stat: ReturnType<typeof lstatSync>;
    try {
      stat = lstatSync(full);
    } catch (error) {
      // Deleted but not yet staged: git still lists it; scan what is on disk.
      const code = (error as NodeJS.ErrnoException).code;
      if (code === 'ENOENT' || code === 'ENOTDIR') continue;
      throw error;
    }
    // A symlink publishes its target string, whatever it points at: scan the string.
    if (stat.isSymbolicLink()) {
      yield { path, content: `${readlinkSync(full)}\n`, isSymlink: true };
      continue;
    }
    if (!stat.isFile()) continue;
    let content: Buffer;
    try {
      content = readFileSync(full);
    } catch {
      throw red(`check-public-tree: ${path} is unreadable, so it cannot be scanned`);
    }
    yield { path, content };
  }
}

/** A login in more files than that is a word of this tree (`box`, `agent`) and nobody's name. */
const MOST_NAMED = 20;

async function check(root: string, runner: Runner): Promise<number> {
  const login = localLoginWords(process.env);
  const words = parseWords(process.env['PUBLIC_TREE_PRIVATE_WORDS']);
  const named: string[] = [];
  let files = 0;
  let links = 0;
  let sawSelf = false;
  const findings: string[] = [];
  for await (const entry of eachEntry(root, runner)) {
    if (entry.isSymlink === true) links += 1;
    else files += 1;
    if (entry.path === SELF && entry.isSymlink !== true) sawSelf = true;
    findings.push(...scanEntry(entry, words));
    if (names(entry, login)) named.push(`${entry.path}: ${RULES.word}`);
  }
  if (!sawSelf) {
    throw red('check-public-tree: the scan does not see this file, so its root is wrong');
  }
  const isName = login.length > 0 && named.length <= MOST_NAMED;
  if (isName) findings.push(...named.filter((one) => !findings.includes(one)));
  const many = words.length + (isName ? 1 : 0);
  const wordsNote =
    many === 0
      ? 'no private words (PUBLIC_TREE_PRIVATE_WORDS unset)'
      : `${many} private words${isName ? ', the local login included' : ''}`;
  const loginNote =
    login.length > 0 && !isName
      ? `; the local login is a word in ${named.length} of them, so it is not taken for a name`
      : '';
  const scanned = `scanned ${files} files and ${links} symlink targets, ${wordsNote}${loginNote}`;
  if (findings.length === 0) {
    process.stderr.write(`check-public-tree: green, ${scanned}\n`);
    return EXIT.ok;
  }
  process.stderr.write(`check-public-tree: ${scanned}\n${findings.sort().join('\n')}\n`);
  // The last line says it too: behind a pipe (`| tail`) the exit code is lost, and one was pushed.
  throw red(
    `check-public-tree: RED, DO NOT PUSH: ${findings.length} finding(s), a rule per file, the value withheld`,
  );
}

if (import.meta.main) {
  await main(async () => {
    const args = parseArgs(process.argv.slice(2), ['self-test']);
    onlyFlags(args, ['self-test']);
    if (args.positional.length > 0) throw usage(`unexpected argument ${args.positional[0]}`);
    if (flagBool(args, 'help')) {
      process.stdout.write(`${HELP}\n`);
      return EXIT.ok;
    }
    if (flagBool(args, 'self-test')) {
      const fails = selfTest();
      if (fails.length > 0) throw red(fails.join('\n'));
      process.stdout.write(`check-public-tree self-test: all ${CASES.length} cases pass\n`);
      return EXIT.ok;
    }
    return check(realpathSync(resolve(import.meta.dir, '..')), run);
  });
}
