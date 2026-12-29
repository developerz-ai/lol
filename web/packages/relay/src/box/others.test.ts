import { afterAll, expect, setDefaultTimeout, test } from 'bun:test';
import { startBox } from './testing/box';
import { closeLeft } from './testing/sshd';

setDefaultTimeout(120_000);
afterAll(closeLeft);

test("one of the user's own tmux is closed, and off the list though an older look still has it", async () => {
  await using box = await startBox();
  await box.sshd.shell(`tmux new-session -d -s "it's my work"; tmux new-session -d -s "it's"`);
  const sessions = await box.again();
  const named = (name: string) => sessions.list().find(({ goal }) => goal === name);
  const [work, its] = [named("it's my work"), named("it's")];
  const [id, began] = [its?.id ?? '', its?.startedAt ?? 0];
  await sessions.end(id, began);
  expect(sessions.list().map(({ goal }) => goal)).toEqual(["it's my work"]);
  expect(await box.sshd.shell(`tmux list-sessions -F '#{session_name}'`)).toBe("it's my work\n");
  const other = { path: '/', cmd: 'bash', says: null };
  const both = [
    { ...other, name: "it's", began },
    { ...other, name: "it's my work", began: work?.startedAt ?? 0 },
  ];
  sessions.hear({ t: 'others', list: both });
  expect(sessions.list()).toHaveLength(1);
  // Gone from the server's own list it may come back as another one.
  sessions.hear({ t: 'others', list: both.slice(1) });
  sessions.hear({ t: 'others', list: both });
  expect(sessions.list()).toHaveLength(2);
  await sessions.end(id, began); // over there it is gone already, and that is what was wanted
  await expect(sessions.end(id, began)).rejects.toThrow('not there any more');
  // The last one takes the tmux server with it: then none is there, which is no failure either.
  await box.sshd.shell('tmux kill-server');
  sessions.hear({ t: 'others', list: both.slice(1) });
  await sessions.end(work?.id ?? '', work?.startedAt);
  expect(sessions.list()).toEqual([]);
});

test('another one that took the name since is left alone, before the next look and after it', async () => {
  await using box = await startBox();
  const names = () => box.sshd.shell(`tmux list-sessions -F '#{session_name}'`);
  await box.sshd.shell('tmux new-session -d -s keep; tmux new-session -d -s work');
  const sessions = await box.again();
  const work = () => sessions.list().find(({ goal }) => goal === 'work');
  const [id, began] = [work()?.id ?? '', work()?.startedAt ?? 0];
  // Whoever does not say which one is meant ends none: a page that only left it, for one.
  await expect(sessions.end(id)).rejects.toThrow('left alone');
  await box.sshd.shell('tmux kill-session -t =work; tmux new-session -d -s work');
  const other = { name: 'work', path: '/', cmd: 'bash', says: null };
  sessions.hear({ t: 'others', list: [{ ...other, began }] });
  await sessions.end(id, began);
  expect(await names()).toBe('keep\nwork\n');
  // It has the name, but it is not the one that was closed: the next look shows it.
  const seen = (await box.again()).list().find(({ goal }) => goal === 'work');
  const now = seen?.startedAt ?? 0;
  // tmux counts in seconds: its number of the session is the rest. `keep` was 0, the first one 1.
  const second = await box.sshd.shell(`tmux display-message -p -t =work: '#{session_created}'`);
  expect([began % 1000, now]).toEqual([1, Number(second) * 1000 + 2]);
  sessions.hear({ t: 'others', list: [{ ...other, began: now }] });
  expect(work()).toMatchObject({ id, startedAt: now });
  await expect(sessions.end(id, began)).rejects.toThrow('left alone');
  expect(await names()).toBe('keep\nwork\n');
  // So one that began in the same second is another one.
  sessions.hear({ t: 'others', list: [{ ...other, began: now - 1 }] });
  await sessions.end(id, now - 1);
  expect(await names()).toBe('keep\nwork\n');
  sessions.hear({ t: 'others', list: [{ ...other, began: now }] });
  await sessions.end(id, now);
  expect(await names()).toBe('keep\n');
});

test('a tmux that is started again between the look and the end loses nothing', async () => {
  await using box = await startBox();
  await box.sshd.shell('tmux new-session -d -s work');
  const sessions = await box.again();
  const [work] = sessions.list();
  // The first session of the new one has the number that the closed one had.
  await box.sshd.write(
    'bin/tmux',
    `#!/bin/sh
case "$*" in *"_id} #{session_created}"*)
  /usr/bin/tmux "$@"
  old=$(/usr/bin/tmux display-message -p '#{pid}')
  /usr/bin/tmux kill-server
  while kill -0 "$old" 2>/dev/null; do sleep 0.02; done
  until [ "$(date +%s)" -gt ${Math.floor((work?.startedAt ?? 0) / 1000)} ]; do sleep 0.02; done
  /usr/bin/tmux new-session -d -s other >/dev/null 2>&1
  exit 0 ;;
esac
exec /usr/bin/tmux "$@"
`,
    0o755,
  );
  await sessions.end(work?.id ?? '', work?.startedAt);
  const left = await box.sshd.shell(`tmux list-sessions -F '#{session_id} #{session_name}'`);
  expect(left).toBe('$0 other\n');
});

test.each([
  ['a tmux that is not there', 'exit 127', 'tmux on the server failed'],
  [
    'one that may not be asked',
    'echo "error connecting to /tmp/x (Permission denied)"; exit 1',
    'Permission denied',
  ],
])('%s closed nothing, and the terminal stays', async (_, does, says) => {
  await using box = await startBox();
  await box.sshd.shell('tmux new-session -d -s work');
  const sessions = await box.again();
  const [work] = sessions.list();
  // Only for the question of the close: the looks go on as before.
  const stub = `case "$*" in *"_id} #{session_created}"*) ${does} ;; esac\nexec /usr/bin/tmux "$@"`;
  await box.sshd.write('bin/tmux', `#!/bin/sh\n${stub}\n`, 0o755);
  await expect(sessions.end(work?.id ?? '', work?.startedAt)).rejects.toThrow(says);
  expect(sessions.list()).toEqual(work === undefined ? [] : [work]);
});

test("a page that asks for the user's own tmux before it was told is not turned away", async () => {
  await using box = await startBox();
  await box.sshd.shell('tmux new-session -d -s work');
  const sessions = await box.again();
  const id = sessions.list().find(({ goal }) => goal === 'work')?.id ?? '';
  // The connection was lost and is back: nobody has looked at the other tmux yet.
  sessions.begin();
  sessions.hear({ t: 'others', list: [] });
  expect(() => sessions.tmux(id)).toThrow('not there any more');
  sessions.begin();
  expect(sessions.tmux(id)).toEqual({ name: 'work', ours: false });
});
