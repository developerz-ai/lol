import { expect, setDefaultTimeout, test } from 'bun:test';
import { existsSync } from 'node:fs';
import { startSshd } from './sshd';

setDefaultTimeout(120_000);

test('a test server that is closed leaves nothing running and nothing on the disk', async () => {
  const sshd = await startSshd();
  const loop = 'until [ -e ~/never ]; do sleep 0.02; done';
  const waits = await sshd.shell(`setsid sh -c '${loop}' >/dev/null 2>&1 & echo $!`);
  await sshd.shell('tmux new-session -d -s work');
  const tmux = await sshd.shell(`tmux display-message -p '#{pid}'`);
  const pids = [waits, tmux].map(Number);
  // One that stands still hears of no polite end.
  process.kill(Number(tmux), 'SIGSTOP');
  await sshd[Symbol.asyncDispose]();
  expect([sshd.home, ...pids.map((pid) => `/proc/${pid}/cwd`)].filter(existsSync)).toEqual([]);
});
