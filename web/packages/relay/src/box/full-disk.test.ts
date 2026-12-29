// Sessions on a server whose disk takes nothing any more.
import { afterAll, expect, setDefaultTimeout, test } from 'bun:test';
import type { Session } from '@web/protocol';
import { vitals } from '../testing/host';
import { startBox, type TestBox } from './testing/box';
import { closeLeft } from './testing/sshd';

setDefaultTimeout(120_000);
afterAll(closeLeft);

const DIR = '~/workspace/acme/shop';

/** From now on these files of a session cannot be written there, as on a full disk. */
const full = (box: TestBox, ...names: readonly string[]) =>
  box.sshd.write(
    'bin/mv',
    `#!/bin/sh
case "$*" in ${names.map((name) => `*/${name}.new*`).join(' | ')})
  echo 'mv: No space left on device' >&2; exit 1 ;;
esac
exec /usr/bin/mv "$@"
`,
    0o755,
  );

test('on a full disk nothing begins that nobody would know of', async () => {
  await using box = await startBox();
  const web = () => box.sshd.shell('ls .lol/web');
  await full(box, 'meta.json');
  const lol = { dir: DIR, kind: 'lol', line: '/goal x' } as const;
  await expect(box.sessions.start(lol)).rejects.toThrow('disk of the server is full');
  expect(await web()).toBe('');
  await full(box, 'pid');
  const shell = { dir: DIR, kind: 'shell' } as const;
  await expect(box.sessions.start(shell)).rejects.toThrow('disk of the server is full');
  expect(await box.sshd.shell('tmux -L lol ls 2>&1')).not.toContain('window');
  // A task waits until there is room, and then begins by itself, once.
  const { id, state } = await box.sessions.start(lol);
  expect(state).toBe('queued');
  expect(await box.sshd.shell('tmux -L lol ls 2>&1')).not.toContain('window');
  await box.sshd.shell('rm bin/mv');
  box.sessions.hear({ t: 'vitals', up: 1, vitals: vitals(0) }); // the next look at the box
  await box.until(id, 'working');
  expect((await box.sshd.read('lol-args'))?.split('\n')).toHaveLength(2);
});

test('lol that died on a full disk is not begun again and again', async () => {
  await using box = await startBox();
  const { id } = await box.sessions.start({ dir: DIR, kind: 'lol', line: '/goal long work' });
  await box.until(id, 'working');
  await full(box, 'tries');
  await box.sessions.talk.say(id, 'die');
  const over = (s: Session) => s.state === 'ended' && s.reason?.includes('could not go on');
  const ended = await box.until(id, (s) => over(s) === true);
  expect(ended.reason).toContain('The disk of the server is full.');
  expect(await box.sshd.read('lol-args')).toBe('\n');
});
