import { afterAll, expect, setDefaultTimeout, test } from 'bun:test';
import { startBox } from './testing/box';
import { closeLeft } from './testing/sshd';

setDefaultTimeout(30_000);
afterAll(closeLeft);

test("one of the user's own tmux is closed, and off the list though an older look still has it", async () => {
  await using box = await startBox();
  await box.sshd.shell(`tmux new-session -d -s "it's my work"; tmux new-session -d -s "it's"`);
  const sessions = await box.again();
  const named = (name: string) => sessions.list().find(({ goal }) => goal === name)?.id ?? '';
  const [work, its] = [named("it's my work"), named("it's")];
  await sessions.end(its);
  expect(sessions.list().map(({ goal }) => goal)).toEqual(["it's my work"]);
  expect(await box.sshd.shell(`tmux list-sessions -F '#{session_name}'`)).toBe("it's my work\n");
  const other = { path: '/', cmd: 'bash', created: 1 };
  const both = [
    { ...other, name: "it's" },
    { ...other, name: "it's my work" },
  ];
  sessions.hear({ t: 'others', list: both });
  expect(sessions.list()).toHaveLength(1);
  // Gone from the server's own list it may come back as another one.
  sessions.hear({ t: 'others', list: both.slice(1) });
  sessions.hear({ t: 'others', list: both });
  expect(sessions.list()).toHaveLength(2);
  await sessions.end(its); // over there it is gone already, and that is what was wanted
  await expect(sessions.end(its)).rejects.toThrow('not there any more');
  await sessions.end(work);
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
