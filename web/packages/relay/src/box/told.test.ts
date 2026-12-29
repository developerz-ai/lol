// A lol that somebody runs by hand, in a terminal of ours and in a tmux of their own.
import { afterAll, expect, setDefaultTimeout, test } from 'bun:test';
import type { Session, SessionState } from '@web/protocol';
import { Others } from './others';
import { Shells } from './shells';
import { startBox, type } from './testing/box';
import { closeLeft } from './testing/sshd';

setDefaultTimeout(120_000);
afterAll(closeLeft);

test('a lol that somebody runs in a terminal tells how it goes, also in their own tmux', async () => {
  await using box = await startBox();
  // bash under lol's name: a script would go by the name of what reads it.
  await box.sshd.shell('mkdir named && cp /bin/bash named/lol');
  const say = (title: string) => box.sshd.write('says', title);
  await box.sshd.write(
    'play.sh',
    `while [[ ! -e ~/over ]]; do printf '\\033]2;%s\\a' "$(<~/says)"; sleep 0.05; done\n`,
  );
  await say('lol · acme/shop · build 60% · ~25m · 2 PRs · ~$3');
  const ours = await box.sessions.start({ dir: '~/workspace/acme/shop', kind: 'shell' });
  await type(box, ours.id, '~/named/lol ~/play.sh');
  await box.sshd.shell('tmux new-session -d -s mine "$HOME/named/lol $HOME/play.sh"');
  /** One look at a time: the probe answers them in a row. */
  const until = async (is: (sessions: readonly Session[]) => boolean): Promise<void> => {
    while (!is(box.sessions.list())) {
      box.all();
      await Bun.sleep(150);
    }
  };
  const both = async (state: SessionState): Promise<readonly Session[]> => {
    await until((all) => all.length === 2 && all.every((one) => one.state === state));
    return box.sessions.list();
  };
  for (const one of await both('working')) expect(one).toMatchObject({ unseen: false });
  await say('✓ lol · acme/shop · done');
  const done = await both('done');
  for (const one of done) expect(one).toMatchObject({ kind: 'shell', runs: 'lol', unseen: true });
  for (const { id } of done) box.sessions.seen(id);
  expect(box.sessions.list().map(({ unseen }) => unseen)).toEqual([false, false]);
  for (const [title, state] of [
    ['? lol · acme/shop · 2 picks', 'asking'],
    ['⏸ lol · acme/shop · resumes 14:05', 'parked'],
    ['⏸ lol · acme/shop · paused', 'paused'],
    ['⏸ lol · acme/shop · no key for the database', 'blocked'],
    ['✗ lol · acme/shop · over budget', 'stopped'],
    ['lol · acme/shop', 'idle'],
    ['✓ lol · acme/shop · done', 'done'],
  ] as const) {
    await say(title);
    await both(state);
  }
  // One that has left says nothing any more, whatever stands in the title.
  await box.sshd.write('over', '');
  await until((all) => all.length === 1 && all[0]?.runs === null);
  expect(box.sessions.list()).toMatchObject([{ id: ours.id, state: 'idle', unseen: false }]);
});

test('a run that was over before the first look is news in a terminal that was known, and only there', () => {
  const shells = new Shells();
  shells.front('known', { dir: '/w', runs: null });
  for (const id of ['known', 'new']) {
    shells.front(id, { dir: '/w', runs: 'lol' });
    shells.says(id, 'done', 5);
  }
  expect(shells.of('known').said).toMatchObject({ state: 'done', unseen: true });
  expect(shells.of('new').said).toEqual({ state: 'done', changedAt: 5, unseen: false });
  shells.drop('known');
  shells.front('known', { dir: '/w', runs: 'lol' });
  shells.says('known', 'done', 6);
  expect(shells.of('known').said?.unseen).toBe(false);
});

test('of a tmux session begun anew under the same name nothing of the one before it counts', () => {
  const others = new Others({
    box: 'b',
    home: () => '/home/me',
    changed: () => undefined,
    gone: () => undefined,
    end: async () => undefined,
  });
  const look = (began: number, says: SessionState | null) => {
    others.hear([{ name: 'mine', path: '/w', cmd: 'lol', says, began }]);
    return others.list()[0];
  };
  expect(look(1, 'done')).toMatchObject({ unseen: false, changedAt: 1 });
  look(1, 'working');
  expect(look(1, 'done')).toMatchObject({ unseen: true });
  expect(look(2, 'done')).toMatchObject({ unseen: false, changedAt: 2 });
  // Known without a lol in it, and then with one that is done already.
  look(3, null);
  expect(look(3, 'done')).toMatchObject({ unseen: true });
});
