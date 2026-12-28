// Every script that talks to GitHub refuses (75) without gh, naming the fix, instead of a red 1.
import { afterAll, expect, test } from 'bun:test';
import { mkdtempSync, rmSync, symlinkSync } from 'node:fs';
import { tmpdir } from 'node:os';
import { dirname, join } from 'node:path';

const root = join(import.meta.dir, '..');
// A PATH of bun and git alone (the scripts that read the repo first need git); never gh.
const bin = mkdtempSync(join(tmpdir(), 'lol-no-gh-'));
afterAll(() => rmSync(bin, { recursive: true, force: true }));
symlinkSync(Bun.which('git') ?? '/usr/bin/git', join(bin, 'git'));
const path = [dirname(process.execPath), bin];

const cases: Record<string, string[]> = {
  'pr-wait': ['1'],
  'pr-merge': ['1'],
  'pr-resolve': ['1'],
  'pr-reply': ['1', '--file', 'x.json'],
  'pr-threads': ['1'],
  integrate: ['1'],
  'ci-failures': ['1'],
  state: [],
};

test.each(Object.entries(cases))('%s without gh: 75 and the install line', (script, args) => {
  if (Bun.which('gh', { PATH: path.join(':') }) !== null) return; // gh installed beside bun
  const p = Bun.spawnSync(['bun', join(root, 'scripts', `${script}.ts`), ...args], {
    cwd: root,
    env: { PATH: path.join(':'), HOME: process.env['HOME'] ?? '' },
  });
  expect({ code: p.exitCode, err: p.stderr.toString() }).toMatchObject({ code: 75 });
  expect(p.stderr.toString()).toContain('gh not found');
});
