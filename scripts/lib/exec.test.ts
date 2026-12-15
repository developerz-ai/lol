import { describe, expect, test } from 'bun:test';
import { mkdtempSync, readFileSync, rmSync } from 'node:fs';
import { tmpdir } from 'node:os';
import { join } from 'node:path';
import { run } from './exec';

describe('run', () => {
  test('a command past its timeout is killed and reported, not waited on', async () => {
    const result = await run(['sleep', '5'], { timeoutMs: 100 });
    expect(result.timedOut).toBe(true);
    expect(result.code).toBe(124);
    expect(result.ms).toBeLessThan(3000);
  });

  test('a missing command is 127, not an exception', async () => {
    const result = await run(['lol-no-such-tool-xyz']);
    expect(result.code).toBe(127);
  });

  test('a failing command keeps its code and stderr', async () => {
    const result = await run(['sh', '-c', 'echo out; echo err >&2; exit 3']);
    expect(result).toMatchObject({ code: 3, stdout: 'out\n', stderr: 'err\n', timedOut: false });
  });

  test('a logFile gets the output instead of memory', async () => {
    const dir = mkdtempSync(join(tmpdir(), 'lol-exec-'));
    try {
      const log = join(dir, 'a', 'b.log');
      const result = await run(['sh', '-c', 'echo one; echo two >&2'], { logFile: log });
      expect(result.stdout).toBe('');
      expect(readFileSync(log, 'utf8').split('\n').sort()).toEqual(['', 'one', 'two']);
    } finally {
      rmSync(dir, { recursive: true, force: true });
    }
  });

  test('env adds and removes variables; input reaches stdin; cwd is honoured', async () => {
    // biome-ignore lint/suspicious/noTemplateCurlyInString: a shell expansion, not a template
    const result = await run(['sh', '-c', 'cat; echo "${A:-unset}${HOME:+home}"; pwd'], {
      env: { A: 'x', HOME: undefined },
      input: 'in\n',
      cwd: '/',
    });
    expect(result.stdout).toBe('in\nx\n/\n');
  });
});
