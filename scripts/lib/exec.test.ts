import { describe, expect, test } from 'bun:test';
import { existsSync, mkdtempSync, readdirSync, readFileSync, rmSync, writeFileSync } from 'node:fs';
import { tmpdir } from 'node:os';
import { dirname, join } from 'node:path';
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
    // Killed. The first process takes the orphan a moment later, and in some containers never: until
    // then it is a zombie, which is dead and still answers a signal.
    const gone = async (): Promise<boolean> => {
      for (let i = 0; i < 40; i += 1) {
        try {
          process.kill(pid, 0);
        } catch {
          return true;
        }
        const ps = await run(['ps', '-o', 'stat=', '-p', String(pid)]);
        if (/^\s*Z/.test(ps.stdout)) return true;
        await Bun.sleep(50);
      }
      return false;
    };
    expect(await gone()).toBe(true);
  }, 15_000); // the 5 s TERM grace, then KILL

  // What a container without a first process that takes orphans is like, for all that stands under it.
  test.if(process.platform === 'linux' && Bun.which('python3') !== null)(
    'a dead member of the group that nobody takes is not waited for',
    async () => {
      const file = join(mkdtempSync(join(tmpdir(), 'lol-exec-')), 'timed.ts');
      try {
        writeFileSync(
          file,
          `import { run } from '${join(import.meta.dir, 'exec.ts')}';
const result = await run(['sh', '-c', 'sleep 30 & sleep 30'], { timeoutMs: 100 });
console.log(result.code, result.ms < 3000);`,
        );
        // It takes the orphans of all below it (PR_SET_CHILD_SUBREAPER) and never waits for one.
        const taker = `import ctypes, subprocess, sys
ctypes.CDLL(None).prctl(36, 1, 0, 0, 0)
sys.exit(subprocess.call(sys.argv[1:]))`;
        const result = await run(['python3', '-c', taker, process.execPath, file]);
        expect([result.stdout, result.stderr]).toEqual(['124 true\n', '']);
        expect(result.ms).toBeLessThan(4000);
      } finally {
        rmSync(dirname(file), { recursive: true, force: true });
      }
    },
    15_000,
  );

  test.if(process.platform === 'linux' && Bun.which('python3') !== null)(
    'a process whose first thread has ended is killed all the same',
    async () => {
      const dir = mkdtempSync(join(tmpdir(), 'lol-exec-'));
      try {
        // It ignores SIGTERM and holds no pipe; its state is a zombie's while its other thread works.
        const half = `import ctypes, os, signal, sys, threading, time
if os.fork(): time.sleep(30)
signal.signal(signal.SIGTERM, signal.SIG_IGN)
for fd in (0, 1, 2): os.close(fd)
def work():
    while ') Z ' not in open(f'/proc/{os.getpid()}/stat').read(): time.sleep(0.01)
    with open(sys.argv[1] + '.new', 'w') as f: f.write(str(os.getpid()))
    os.rename(sys.argv[1] + '.new', sys.argv[1])
    time.sleep(60)
threading.Thread(target=work).start()
ctypes.CDLL(None).pthread_exit(None)`;
        const file = join(dir, 'pid');
        const result = await run(['python3', '-c', half, file], { timeoutMs: 2000 });
        expect(result.code).toBe(124);
        const pid = readFileSync(file, 'utf8');
        const tasks = (): number => {
          try {
            return readdirSync(`/proc/${pid}/task`).length;
          } catch (error) {
            const code = (error as NodeJS.ErrnoException).code ?? '';
            if (['ENOENT', 'ESRCH'].includes(code)) return 0; // taken, maybe while it was read
            throw error;
          }
        };
        for (let i = 0; i < 40 && tasks() > 1; i += 1) await Bun.sleep(50);
        expect(tasks()).toBeLessThan(2);
      } finally {
        rmSync(dir, { recursive: true, force: true });
      }
    },
    15_000,
  );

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
