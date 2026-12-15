import { describe, expect, test } from 'bun:test';
import { existsSync, mkdtempSync, readFileSync, rmSync } from 'node:fs';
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

  test('a timeout kills the whole group: a grandchild holding the pipe does not keep us waiting', async () => {
    const result = await run(['sh', '-c', 'sleep 30 & sleep 30'], { timeoutMs: 100 });
    expect(result.code).toBe(124);
    expect(result.ms).toBeLessThan(3000);
  });

  test('a descendant that ignores SIGTERM and closed its pipes is killed too', async () => {
    // The subshell ignores TERM (exec keeps an ignored signal ignored) and drops the pipes; the
    // leader prints its pid and dies on TERM.
    const result = await run(
      ['sh', '-c', '(trap "" TERM; exec sleep 30 >/dev/null 2>&1 </dev/null) & echo $!; sleep 30'],
      { timeoutMs: 200 },
    );
    expect(result.code).toBe(124);
    const pid = Number(result.stdout.trim());
    expect(pid).toBeGreaterThan(0);
    // Killed; init reaps the orphan a moment later (until then it is a zombie, still signalable).
    const gone = async (): Promise<boolean> => {
      for (let i = 0; i < 40; i += 1) {
        try {
          process.kill(pid, 0);
        } catch {
          return true;
        }
        await Bun.sleep(50);
      }
      return false;
    };
    expect(await gone()).toBe(true);
  }, 15_000); // the 5 s TERM grace, then KILL

  test('an abort kills the command and is 130', async () => {
    const controller = new AbortController();
    setTimeout(() => controller.abort(), 100);
    const result = await run(['sleep', '5'], { signal: controller.signal });
    expect(result.code).toBe(130);
    expect(result.ms).toBeLessThan(3000);
  });

  test('an already-cancelled run starts nothing', async () => {
    const dir = mkdtempSync(join(tmpdir(), 'lol-exec-'));
    try {
      const marker = join(dir, 'ran');
      const controller = new AbortController();
      controller.abort();
      const result = await run(['sh', '-c', `touch ${marker}`], { signal: controller.signal });
      expect(result.code).toBe(130);
      expect(existsSync(marker)).toBe(false);
    } finally {
      rmSync(dir, { recursive: true, force: true });
    }
  });

  test('a log that cannot be opened fails before anything is started', async () => {
    const dir = mkdtempSync(join(tmpdir(), 'lol-exec-'));
    try {
      const marker = join(dir, 'ran');
      // The log path is a directory: openSync fails, and the command never runs.
      const error = await run(['sh', '-c', `touch ${marker}`], { logFile: dir }).catch(
        (e: unknown) => e,
      );
      expect(error).toBeInstanceOf(Error);
      expect(existsSync(marker)).toBe(false);
    } finally {
      rmSync(dir, { recursive: true, force: true });
    }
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
