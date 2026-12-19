// CLAUDE.md stays true about the dev scripts: every bin/ script has its line in the Commands
// block, every line names a script that exists, and each answers -h with exit 0 (CLAUDE.md
// promises "Every script has -h"). The status line points to § Limits instead of keeping a list.

import { describe, expect, test } from 'bun:test';
import { readdirSync, readFileSync } from 'node:fs';
import { join } from 'node:path';

const root = join(import.meta.dir, '../..');
const claudeMd = readFileSync(join(root, 'CLAUDE.md'), 'utf8');

/** The bin/ names the first ```bash block of a markdown text lists, one per line start. */
export function listedScripts(markdown: string): string[] {
  const block = markdown.split('```bash\n')[1]?.split('```')[0] ?? '';
  return [
    ...new Set(block.split('\n').flatMap((l) => /^bin\/([a-z][\w-]*)/.exec(l)?.[1] ?? [])),
  ].sort();
}

/** The scripts in bin/: everything but the shell library they source. */
const scripts = readdirSync(join(root, 'bin'))
  .filter((f) => f !== 'lib.sh')
  .sort();

describe('listedScripts', () => {
  test('a script missing from the block is missing from the list', () => {
    const md = '# x\n```bash\nbin/check   # the gate\nbin/test x\nnot bin/dev\n```\nbin/ci\n';
    expect(listedScripts(md)).toEqual(['check', 'test']);
  });
});

describe('CLAUDE.md', () => {
  test('lists every bin/ script, and only scripts that exist', () => {
    expect(listedScripts(claudeMd)).toEqual(scripts);
  });

  test('the status line is dated and points to § Limits', () => {
    const status = claudeMd.split('\n').find((l) => l.startsWith('**Status'));
    expect(status).toMatch(/As of \d{4}-\d{2}-\d{2}/);
    expect(status).toContain('00-thesis.md` § Limits');
  });

  test('every bin/ script answers -h with exit 0', async () => {
    const results = await Promise.all(
      scripts.map(async (name) => {
        const child = Bun.spawn([join(root, 'bin', name), '-h'], {
          cwd: root,
          stdout: 'pipe',
          stderr: 'pipe',
        });
        const code = await child.exited;
        const out = await new Response(child.stdout).text();
        return { name, code, help: out.trim().length > 0 };
      }),
    );
    expect(results).toEqual(scripts.map((name) => ({ name, code: 0, help: true })));
  }, 60_000);
});
