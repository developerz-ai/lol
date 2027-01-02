import { describe, expect, test } from 'bun:test';
import { localLoginWords, parseWords, RULES, scanTree, type TreeEntry } from './public-tree';

// Fragments, so this file never matches the rules it tests.
const domain = 'developerz';
const owner = 'sebyx07';
const b = 'BEGIN';
const home = '/ho' + 'me';
const at = '@';
const tilde = '~';
const secrets = 'secr' + 'ets';

const scan = (content: TreeEntry['content'], path = 'a.md', words: string[] = []): string[] =>
  scanTree([{ path, content }], words);
const rules = (content: TreeEntry['content'], path = 'a.md', words: string[] = []): string[] =>
  scan(content, path, words).map((f) => f.slice(`${path}: `.length));
const binary = (text: string): Uint8Array => new TextEncoder().encode(`x\0${text}`);

describe('scanTree findings', () => {
  test('a home directory is flagged; CI and placeholder homes are not', () => {
    expect(rules(`cd ${home}/someone/src`)).toEqual([RULES.home]);
    expect(rules(`open /Us${'ers'}/alice`)).toEqual([RULES.home]);
    expect(rules(`${home}/runner/work ${home}/user ${home}/me /Users/you`)).toEqual([]);
    // An allowed name stays allowed after a slash (a file URL); the bash sed flagged it.
    expect(rules(`see file://${home}/me/app`)).toEqual([]);
    // Inside a longer path the prefix is not a home: grep's (^|[^A-Za-z0-9_.-]) guard.
    expect(rules(`x/var${home}/someone`)).toEqual([]);
  });

  test('reserved domains (RFC 2606/6761) are never private: hostile-looking test fixtures pass', () => {
    // The incident: a userinfo URL in a security test read as an email, and the test was deleted.
    expect(rules(`fetch https://user${at}evil.example/x`)).toEqual([]);
    for (const host of [
      'a.example',
      'example.com',
      'x.example.org',
      'example.net',
      'b.test',
      'c.invalid',
      'd.localhost',
    ])
      expect(rules(`mail ops${at}${host}`)).toEqual([]);
    expect(rules(`see api.${domain}.ai.example and ci.${domain}.ai.test`)).toEqual([]);
    // Not reserved: still flagged.
    expect(rules(`mail ops${at}evil.com`)).toEqual([RULES.email]);
    expect(rules(`mail ops${at}example.co`)).toEqual([RULES.email]);
    expect(rules(`see api.${domain}.ai`)).toEqual([RULES.host]);
    expect(rules(`see api.${domain}.ai.attacker`)).toEqual([RULES.host]);
  });

  test('a project key with - or _ in its body is a token', () => {
    const body = `${'A'.repeat(10)}-${'b'.repeat(10)}_${'C'.repeat(12)}`;
    expect(rules(`key = sk-${'proj'}-${body}`)).toEqual([RULES.token]);
  });

  test('an agent scratch path is flagged; a plain tmp path is not', () => {
    expect(rules('in /tmp/claude-' + '1001/s/x')).toEqual([RULES.scratch]);
    expect(rules('in /tmp/claude-x/s and /tmp/lol/')).toEqual([]);
  });

  test('an internal host is flagged; the public site and the bare domain are not', () => {
    expect(rules(`https://mcp.${domain}.ai/v1`)).toEqual([RULES.host]);
    expect(rules(`https://A.B.${domain.toUpperCase()}.AI`)).toEqual([RULES.host]);
    expect(rules(`https://www.${domain}.ai and https://${domain}.ai/docs`)).toEqual([]);
    expect(rules(`https://lol.${domain}.ai/relay.sh, wss://ultimate.${domain}.ai`)).toEqual([]);
    expect(rules(`https://x.lol.${domain}.ai`)).toEqual([RULES.host]);
  });

  test('a private repository is flagged; public ones are not', () => {
    expect(rules(`see ${domain}-ai/vault`)).toEqual([RULES.repo]);
    expect(rules(`github.com/${owner}/secretthing`)).toEqual([RULES.repo]);
    expect(rules(`clone github.com/${domain}-ai/lol.git, see ${domain}-ai/lol.`)).toEqual([]);
    expect(rules(`[the router](https://github.com/${domain}-ai/multi-ai-router)`)).toEqual([]);
    expect(rules(`${domain.toUpperCase()}-AI/Lol and ${owner}/codegraph.`)).toEqual([]);
    expect(rules(`/${domain}-ai/vault is a path, not a repo`)).toEqual([]);
  });

  test('an email address is flagged; example, noreply and git addresses are not', () => {
    expect(rules(`mail jane${at}corp.io`)).toEqual([RULES.email]);
    expect(rules(`<noreply${at}anthropic.com> bob${at}example.com git${at}github.com:x`)).toEqual(
      [],
    );
    expect(rules(`1+me${at}users.noreply.github.com no-reply${at}x.io`)).toEqual([]);
    // A decorator in a diff line: the local part would be only punctuation.
    expect(rules(`diff += "+${at}pytest.mark.skip";`)).toEqual([]);
    expect(rules(`mail x+${at}corp.io`)).toEqual([RULES.email]);
    // An escaped line break before an @ is no local part; before an address it hides nothing.
    expect(rules(`'see\\n${at}a.png'`)).toEqual([]);
    expect(rules(`'see\\njane${at}corp.io'`)).toEqual([RULES.email]);
    // SSH names a key exchange by who made it up.
    expect(rules(`KexAlgorithms curve25519-sha256${at}libssh.org,x`)).toEqual([]);
    expect(rules(`mail jane${at}libssh.org`)).toEqual([RULES.email]);
  });

  test('a private key block is flagged, in a binary file too; a public key is not', () => {
    expect(rules(`-----${b} OPENSSH PRIVATE KEY-----`)).toEqual([RULES.key]);
    expect(rules(`-----${b} PRIVATE KEY-----`)).toEqual([RULES.key]);
    expect(rules(binary(`-----${b} RSA PRIVATE KEY-----`), 'k.der')).toEqual([RULES.key]);
    expect(rules(`-----${b} PUBLIC KEY-----`)).toEqual([]);
  });

  test('a secret token is flagged, in a binary file too; a placeholder is not', () => {
    const tokens = [
      `sk-ant-api03-${'a'.repeat(30)}`,
      `sk-proj-${'a'.repeat(32)}`,
      `ghp_${'A'.repeat(36)}`,
      `github_pat_${'A'.repeat(40)}`,
      `AKIA${'A'.repeat(16)}`,
      `xoxb-${'1'.repeat(10)}`,
      `AIza${'A'.repeat(35)}`,
    ];
    for (const token of tokens) expect(rules(`key = "${token}"`)).toEqual([RULES.token]);
    expect(rules(binary(`ghp_${'B'.repeat(36)}`), 'blob.bin')).toEqual([RULES.token]);
    expect(rules('export OPENAI_API_KEY=sk-... ghp_short')).toEqual([]);
  });

  test('a third-party dir is flagged by path; a similar name is not', () => {
    expect(rules('int x;', 'third_party/isocline/src/isocline.c')).toEqual([RULES.vendored]);
    expect(rules('int x;', 'src/vendor/x.hpp')).toEqual([RULES.vendored]);
    expect(rules('int x;', 'vendored/a.h')).toEqual([RULES.vendored]);
    expect(rules('int x;', 'src/vendors/x.hpp')).toEqual([]);
  });

  test('an archive or binary library is flagged by path; source named after one is not', () => {
    expect(rules('x', 'deps/boost.tar.gz')).toEqual([RULES.binary]);
    expect(rules('x', 'lib/libfoo.so.1.2')).toEqual([RULES.binary]);
    expect(rules('x', 'a.jar')).toEqual([RULES.binary]);
    expect(rules('int main() {}', 'src/lol/archive.cpp')).toEqual([]);
    expect(rules('x', 'docs/zip.md')).toEqual([]);
  });

  test('a private word is flagged case-insensitively as a fixed string', () => {
    expect(rules('# runs on QUIMTEL', 'a.md', ['quimtel'])).toEqual([RULES.word]);
    expect(rules('zorblax-io and quim', 'a.md', ['quimtel', 'zorblax.io'])).toEqual([]);
    expect(rules('# runs on QUIMTEL')).toEqual([]);
  });
});

describe('scanTree private config and secret stores', () => {
  test('a home-relative path into private config is flagged, in every spelling of home', () => {
    for (const homeRef of [tilde, '$HOME', ['$', '{HOME}'].join('')])
      for (const place of [
        '.ssh/id_ed25519',
        '.aws/credentials',
        '.gnupg/',
        '.config/gh/hosts.yml',
      ])
        expect(rules(`cat ${homeRef}/${place}`)).toEqual([RULES.privatePath]);
    expect(rules(`see ${tilde}/.ssh`)).toEqual([RULES.privatePath]);
    // A shell quotes the variable, not the path.
    expect(rules(`cat "$HOME"/.${'config'}/gh/hosts.yml`)).toEqual([RULES.privatePath]);
    expect(rules(`cat "${['$', '{HOME}'].join('')}"/.ssh/config`)).toEqual([RULES.privatePath]);
    // The same command inside a JSONL transcript: its quotes are escaped.
    for (const homeRef of ['$HOME', ['$', '{HOME}'].join('')])
      expect(rules(JSON.stringify({ text: `cat "${homeRef}"/.${'config'}/gh/hosts.yml` }))).toEqual(
        [RULES.privatePath],
      );
    expect(rules(`source ${tilde}/.config/someone-tools/env`)).toEqual([RULES.privatePath]);
  });

  test("~/.ssh/authorized_keys is every server's; anything beside it is flagged", () => {
    const keys = `${tilde}/.ssh/authorized_keys`;
    expect(rules(`cat key.pub >> ${keys}; f="$HOME/.ssh/authorized_keys"`)).toEqual([]);
    for (const text of [`${keys}.old`, `${keys} ${tilde}/.ssh/known_hosts`])
      expect({ text, found: rules(text) }).toEqual({ text, found: [RULES.privatePath] });
  });

  test('a shell-escaped space keeps a ~/.config dir name whole: a public prefix is not enough', () => {
    expect(rules(`cat $HOME/.${'config'}/fish\\ backup/settings.ini`)).toEqual([RULES.privatePath]);
    expect(
      rules(JSON.stringify({ text: `cat "$HOME"/.${'config'}/fish\\ plugins/settings.json` })),
    ).toEqual([RULES.privatePath]);
  });

  test("public tools' config dirs and placeholders under ~/.config are allowed", () => {
    expect(
      rules(
        `${tilde}/.config/opencode/AGENTS.md ${tilde}/.config/lol/config.toml ` +
          `$HOME/.config/fish/config.fish ${tilde}/.config/agents/skills ${tilde}/.config/<prog>.options ` +
          `${tilde}/.config/Code/User/mcp.json`,
      ),
    ).toEqual([]);
    // Inside a JSONL transcript, an escaped closing quote is not part of the dir name.
    expect(rules(JSON.stringify({ text: `ls "$HOME/.${'config'}/fish"` }))).toEqual([]);
    expect(rules(`${tilde}/.lol/AGENTS.md ${tilde}/.claude/skills and a/.ssh/x`)).toEqual([]);
  });

  test('a secret-store file name is flagged, as text or as a tracked path; a sample is not', () => {
    expect(rules(`source ${tilde}/pc/${secrets}.env`)).toEqual([RULES.secretFile]);
    expect(rules(`load ${secrets}.yaml and ${secrets.slice(0, -1)}.json`)).toEqual([
      RULES.secretFile,
    ]);
    expect(rules('X=1', `ops/${secrets}.env`)).toEqual([RULES.secretFile]);
    // A test fixture named like a secret but in plain text is a fixture, not a store.
    expect(rules(`write ${secrets.slice(0, -1)}.txt`)).toEqual([]);
    expect(rules(`copy ${secrets}.env.example, see ${secrets}.md and my${secrets}.env.d`)).toEqual(
      [],
    );
  });
});

describe('localLoginWords', () => {
  // Built at runtime: no login name is ever written into the tree.
  const login = ['qz', 'login', String(7 * 6)].join('');

  test("a local run adds the login, from USER or the OS account; it then flags the login's text", () => {
    expect(localLoginWords({ USER: login }, () => 'other')).toEqual([login]);
    expect(localLoginWords({}, () => login)).toEqual([login]);
    expect(
      rules(`ran by ${login.toUpperCase()}`, 'a.md', localLoginWords({ USER: login })),
    ).toEqual([RULES.word]);
  });

  test("CI and generic accounts add nothing: CI's runner home stays allowed", () => {
    expect(localLoginWords({ CI: 'true', USER: login }, () => login)).toEqual([]);
    for (const generic of ['runner', 'root', 'user', 'me', 'box', 'vscode', ''])
      expect(localLoginWords({ USER: generic }, () => generic)).toEqual([]);
  });
});

describe('scanTree binary files and symlinks', () => {
  test('a binary file skips the text rules, as grep -I does', () => {
    const text = `${home}/someone jane${at}corp.io QUIMTEL https://mcp.${domain}.ai`;
    expect(rules(text, 'a.md', ['quimtel']).length).toBe(4);
    expect(rules(binary(text), 'a.bin', ['quimtel'])).toEqual([]);
  });

  test('a symlink target is scanned as text, even with a NUL-free string content', () => {
    const entry: TreeEntry = { path: 'link', content: `${home}/someone/x\n`, isSymlink: true };
    expect(scanTree([entry], [])).toEqual([`link: ${RULES.home}`]);
    expect(scanTree([{ path: 'ok', content: '../docs/x.md\n', isSymlink: true }], [])).toEqual([]);
  });

  test('findings are sorted and unique, one per file and rule, without the matched text', () => {
    const secret = `jane${at}corp.io`;
    const findings = scanTree(
      [
        { path: 'b.md', content: `${secret} and ${secret}` },
        { path: 'a.md', content: `${secret}\n${home}/someone` },
      ],
      [],
    );
    expect(findings).toEqual([
      `a.md: ${RULES.email}`,
      `a.md: ${RULES.home}`,
      `b.md: ${RULES.email}`,
    ]);
    expect(findings.join('\n')).not.toContain(secret);
  });
});

describe('parseWords', () => {
  test('blank and padded entries are dropped or trimmed; commas and newlines both split', () => {
    expect(parseWords(undefined)).toEqual([]);
    expect(parseWords(' , \n')).toEqual([]);
    expect(parseWords(' quimtel ,zorblax.io\n acme \n')).toEqual(['quimtel', 'zorblax.io', 'acme']);
  });
});
