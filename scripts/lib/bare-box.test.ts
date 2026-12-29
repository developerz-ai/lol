import { expect, test } from 'bun:test';
import { closeSync, mkdtempSync, openSync, rmSync } from 'node:fs';
import { tmpdir } from 'node:os';
import { join } from 'node:path';
import { bareBox, bareBoxLacks } from './bare-box';
import { run } from './exec';

test("what is made there is its owner's alone, and the exit code is the command's", async () => {
  const dir = mkdtempSync(join(tmpdir(), 'lol-bare-'));
  try {
    const line = 'umask; mkdir d; ls -ld d | cut -c1-10; exit 79';
    const usual = ['sh', '-c', 'umask 022; exec "$@"', 'sh']; // whatever this account's is
    const r = await run([...usual, ...bareBox(['sh', '-c', line])], { cwd: dir });
    expect(r).toMatchObject({ code: 79, stdout: '0077\ndrwx------\n', stderr: '' });
  } finally {
    rmSync(dir, { recursive: true, force: true });
  }
});

test('a command that a signal ends has the exit code a shell gives it', async () => {
  for (const [signal, code] of [
    ['TERM', 143],
    ['KILL', 137],
  ] as const)
    expect((await run(bareBox(['sh', '-c', `kill -${signal} $$`]))).code).toBe(code);
});

test.if(bareBoxLacks() === undefined)('an orphan that ends there stays a zombie', async () => {
  // The inner shell ends at once, so its child is an orphan, which ends when its input does: when it
  // has, however long that takes, whoever waits for the dead has 0.2 s to take it away.
  const line = `pid=$( (cat <&3 >/dev/null 2>&1 & echo $!) 3</dev/null ); state() { ps -o stat= -p "$pid"; }
    while s=$(state) && [ "\${s#Z}" = "$s" ]; do sleep 0.02; done; sleep 0.2; state`;
  const r = await run(bareBox(['sh', '-c', line]), { timeoutMs: 4000 });
  expect(r).toMatchObject({ timedOut: false, stdout: expect.stringMatching(/^Z/) });
});

test.if(bareBoxLacks() === undefined)(
  'a lock its caller holds is held by the command too',
  async () => {
    const fd = openSync('/dev/null', 'r');
    const r = await run(bareBox(['readlink', '/proc/self/fd/3']), { fds: [fd] });
    closeSync(fd);
    expect(r.stdout).toBe('/dev/null\n');
  },
);

test('what cannot be made is said: on a Mac, or without python3', () => {
  expect(bareBoxLacks('linux', true)).toBeUndefined();
  expect(bareBoxLacks('linux', false)).toContain('no python3');
  expect(bareBoxLacks('darwin', true)).toContain('Linux alone');
});
