// What a restart of a server leaves of its terminals, with real shells in a real tmux.
import { afterAll, expect, setDefaultTimeout, test } from 'bun:test';
import { startProbe } from './probe';
import { startBox, type TestBox, type } from './testing/box';
import { closeLeft } from './testing/sshd';

setDefaultTimeout(120_000);
afterAll(closeLeft);

/** All processes of tmux end at once, and what is there was written before the server began. A shell
 * is at its end for a moment after `kill-server`: after a real restart there is none of before. */
const restart = (box: TestBox) =>
  box.sshd.shell(`tmux -L lol kill-server; tmux kill-server
    for pid in $(cat .lol/web/*/pid); do
      while grep -q . "/proc/$pid/cmdline" 2>/dev/null; do sleep 0.01; done
    done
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
  const { id } = await box.sessions.start({ dir: '~/workspace', kind: 'shell' });
  await type(box, id, 'cd acme/shop');
  await box.until(id, ({ name }) => name === 'acme/shop');
  await restart(box);
  // The one it began in is still there, and is not where it was.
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
  const { sessions } = box;
  await box.again(); // the probe of these is over
  sessions.hear({
    t: 'others',
    list: [{ name: 'mine', path: '/', cmd: 'bash', says: null, began: 1 }],
  });
  expect(sessions.list()).toHaveLength(1);
  sessions.begin();
  const probe = await startProbe(
    box.line,
    (what, size) => sessions.hear(what, size),
    () => undefined,
    () => undefined,
  );
  while (sessions.list().length > 0) await Bun.sleep(5);
  probe.close();
  expect(box.gone).toHaveLength(1);
});

test('more shells than there is time for come in several goes', async () => {
  await using box = await startBox();
  const ids: string[] = [];
  for (let n = 0; n < 3; n += 1) {
    ids.push((await box.sessions.start({ dir: '~', kind: 'shell' })).id);
  }
  await restart(box);
  let more = 0;
  while (await box.sessions.again(0)) more += 1;
  expect(more).toBe(2);
  const back = (await box.again()).list();
  expect(back.map(({ id, state }) => [id, state]).toSorted()).toEqual(
    ids.map((id) => [id, 'idle']).toSorted(),
  );
});
