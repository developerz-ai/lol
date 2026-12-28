import { describe, expect, test } from 'bun:test';
import { cpSync, mkdirSync, mkdtempSync, rmSync, symlinkSync, writeFileSync } from 'node:fs';
import { tmpdir } from 'node:os';
import { join } from 'node:path';
import { CASES, selfTest } from './check-public-tree';
import { run } from './lib/exec';

const cli = join(import.meta.dir, 'check-public-tree.ts');

describe('check-public-tree', () => {
  test('a planted finding in a tracked file fails with its path and rule', async () => {
    const dir = mkdtempSync(join(tmpdir(), 'lol-public-tree-'));
    const home = mkdtempSync(join(tmpdir(), 'lol-public-tree-home-')); // bun writes its caches there
    try {
      // The CLI scans the repository it lives in, so the throwaway repo gets its own copy.
      mkdirSync(join(dir, 'scripts', 'lib'), { recursive: true });
      cpSync(cli, join(dir, 'scripts', 'check-public-tree.ts'));
      for (const lib of ['public-tree', 'exit', 'args', 'exec']) {
        cpSync(join(import.meta.dir, 'lib', `${lib}.ts`), join(dir, 'scripts', 'lib', `${lib}.ts`));
      }
      writeFileSync(join(dir, 'notes.md'), `mail jane${'@'}corp.io\n`);
      // The local login, built at runtime so no name is written into the tree.
      const login = ['qz', 'login', String(7 * 6)].join('');
      writeFileSync(
        join(dir, 'run.jsonl'),
        `{"text":"as ${login}, sourced ~/tools/${'secr'}ets.env"}\n`,
      );
      symlinkSync('/ho' + 'me/someone/x', join(dir, 'link'));
      const env = {
        HOME: home,
        GIT_CONFIG_NOSYSTEM: '1',
        GIT_AUTHOR_NAME: 'Test',
        GIT_AUTHOR_EMAIL: 'test@example.com',
        GIT_COMMITTER_NAME: 'Test',
        GIT_COMMITTER_EMAIL: 'test@example.com',
        GIT_INDEX_FILE: undefined,
        GIT_DIR: undefined,
        PUBLIC_TREE_PRIVATE_WORDS: undefined,
        CI: undefined,
        USER: login,
      };
      for (const argv of [
        ['git', 'init', '-q'],
        ['git', 'add', '-A'],
        ['git', 'commit', '-qm', 'plant'],
      ]) {
        expect((await run(argv, { cwd: dir, env })).code).toBe(0);
      }

      const result = await run(['bun', join(dir, 'scripts', 'check-public-tree.ts')], {
        cwd: dir,
        env,
      });
      expect(result.code).toBe(1);
      expect(result.stderr).toContain('scanned 7 files and 1 symlink targets');
      expect(result.stderr).toContain("link: someone's home directory\n");
      expect(result.stderr).toContain('notes.md: email address\n');
      expect(result.stderr).toContain('run.jsonl: private word\n');
      expect(result.stderr).toContain('run.jsonl: secret-store file\n');
      expect(result.stderr).toContain('1 private words, the local login included');
      expect(result.stderr).not.toContain('corp.io');
      expect(result.stderr).not.toContain(login);
      // Behind `| tail -1` the exit code is gone: the last line alone has to say it.
      expect(result.stderr.trim().split('\n').at(-1)).toContain('RED, DO NOT PUSH: ');

      // A new file is public with the next `git add`: it is scanned before; an ignored one is not.
      writeFileSync(join(dir, 'new.md'), `mail joe${'@'}corp.io\n`);
      writeFileSync(join(dir, 'ignored.md'), `mail jim${'@'}corp.io\n`);
      writeFileSync(join(dir, '.git', 'info', 'exclude'), 'ignored.md\n');
      const again = await run(['bun', join(dir, 'scripts', 'check-public-tree.ts')], {
        cwd: dir,
        env,
      });
      expect(again.stderr).toContain('new.md: email address\n');
      expect(again.stderr).not.toContain('ignored.md');
      expect(again.stderr).not.toContain('GENERIC_LOGINS');

      // In many files it is red all the same: a batch of transcripts is how a real name gets out. What
      // to do when it is an ordinary word is said.
      for (let at = 0; at < 20; at += 1) writeFileSync(join(dir, `a${at}.md`), `as ${login}\n`);
      const many = await run(['bun', join(dir, 'scripts', 'check-public-tree.ts')], {
        cwd: dir,
        env,
      });
      expect(many.code).toBe(1);
      expect(many.stderr).toContain('a19.md: private word\n');
      expect(many.stderr).toContain('a private word is in 21 files. If that is your login');
      expect(many.stderr).not.toContain(login);
    } finally {
      rmSync(dir, { recursive: true, force: true });
      rmSync(home, { recursive: true, force: true });
    }
  }, 30_000);

  test('the self-test passes every fixture case', async () => {
    expect(selfTest()).toEqual([]);
    const result = await run(['bun', cli, '--self-test']);
    expect(result.code).toBe(0);
    expect(result.stdout).toBe(`check-public-tree self-test: all ${CASES.length} cases pass\n`);
  }, 30_000); // a bun start on a loaded shared box

  test('an unknown option is refused as bad usage', async () => {
    const result = await run(['bun', cli, '--selftest']);
    expect(result.code).toBe(64);
  });
});
