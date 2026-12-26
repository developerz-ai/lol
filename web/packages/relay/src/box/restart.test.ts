// What a restart of a server leaves of its terminals, with real shells in a real tmux.
import { afterAll, expect, setDefaultTimeout, test } from 'bun:test';
import { startProbe } from './probe';
import { startBox, type TestBox, type } from './testing/box';
import { closeLeft } from './testing/sshd';

setDefaultTimeout(30_000);
afterAll(closeLeft);

/** All processes of tmux end at once, and what is there was written before the server began. */
const restart = (box: TestBox) =>
  box.sshd.shell(`tmux -L lol kill-server; tmux kill-server
    touch -d @1000000000 .lol/web/*/pid`);

test('a shell is there again after a restart of the server, in the folder it was in', async () => {
  await using box = await startBox();
  const { id } = await box.sessions.start({ dir: '~', kind: 'shell' });
  await type(box, id, 'cd workspace/acme/shop');
  await box.until(id, ({ name }) => name === 'acme/shop');
  await type(box, id, 'sleep 600');
  await box.until(id, ({ runs }) => runs === 'sleep');
  const left = await box.sessions.start({ dir: '~', kind: 'shell' });
  await box.sessions.end(left.id);
  await box.sshd.shell('tmux new-session -d -s mine');
  await restart(box);

  const sessions = await box.again();
  await sessions.again();
  const back = await box.again();
  expect(back.list()).toMatchObject([{ id, state: 'idle', name: 'acme/shop', runs: null }]);
  expect(back.tmux(id).ours).toBe(true);
  const local = id.split('.')[1];
  let screen = '';
  while (!screen.includes('restarted')) {
    screen = await box.sshd.shell(`tmux -L lol capture-pane -p -t ${local}`);
  }
  expect(screen).toContain(
    'The server was restarted. This is a new terminal; sleep ran in the last.',
  );
});

test('a shell whose folder is gone after a restart is at home', async () => {
  await using box = await startBox();
  const { id } = await box.sessions.start({ dir: '~/workspace/acme/shop', kind: 'shell' });
  await box.until(id, 'idle');
  await restart(box);
  await box.sshd.shell('rm -r workspace/acme/shop');
  await box.sessions.again();
  const [back] = (await box.again()).list();
  expect(back).toMatchObject({ id, state: 'idle', name: '~' });
});

test('a shell that was killed while the server ran on is not begun again', async () => {
  await using box = await startBox();
  const { id } = await box.sessions.start({ dir: '~', kind: 'shell' });
  await box.until(id, 'idle');
  await box.sshd.shell('tmux -L lol kill-server');
  await box.sessions.again();
  expect(await box.sshd.shell('tmux -L lol list-sessions 2>&1 || true')).toContain('no server');
});

test("the user's own tmux that a restart ended is off the list", async () => {
  await using box = await startBox();
  await box.sshd.shell('tmux new-session -d -s mine');
  await box.again();
  box.sessions.hear({
    t: 'others',
    list: [{ name: 'mine', path: '/', cmd: 'bash', began: 1 }],
  });
  await box.sshd.shell('tmux kill-server');
  const told: unknown[] = [];
  const probe = await startProbe(
    box.line,
    (what) => void told.push(what),
    () => undefined,
    () => undefined,
  );
  while (!told.some((what) => (what as { t: string }).t === 'others')) await Bun.sleep(5);
  probe.close();
  expect(told).toContainEqual({ t: 'others', list: [] });
});
