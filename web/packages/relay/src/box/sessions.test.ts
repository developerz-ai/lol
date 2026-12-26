import { afterAll, expect, setDefaultTimeout, spyOn, test } from 'bun:test';
import type { Session } from '@web/protocol';
import { vitals } from '../testing/host';
import { startProbe } from './probe';
import { Sessions } from './sessions';
import { quote } from './ssh/command';
import { makeNotes, startBox, type TestBox } from './testing/box';
import { closeLeft } from './testing/sshd';

// Each starts real processes, a login shell and tmux among them, on a machine that may be busy.
setDefaultTimeout(30_000);
afterAll(closeLeft);

const DIR = '~/workspace/acme/shop';

test('a folder that is not there starts nothing', async () => {
  await using box = await startBox();
  await expect(box.sessions.start({ dir: '~/nowhere', kind: 'lol' })).rejects.toThrow(
    'not on the server',
  );
  await expect(box.sessions.start({ dir: 'workspace', kind: 'lol' })).rejects.toThrow('whole path');
  expect(box.sessions.list()).toEqual([]);
});

test('a session starts through the login shell, takes its first line, and works', async () => {
  await using box = await startBox();
  await box.sshd.write('.profile', 'export EXTRA_FROM_PROFILE="from my profile"\n');
  const started = await box.sessions.start({ dir: DIR, kind: 'lol', line: '/goal fix it' });
  expect(started).toMatchObject({
    state: 'starting',
    name: 'acme/shop',
    dir: `${box.sshd.home}/workspace/acme/shop`,
    goal: '/goal fix it',
    percent: null,
  });
  const working = await box.until(started.id, 'working');
  expect(working).toMatchObject({
    percent: 25,
    eta: { seconds: 900, range: null },
    todo: { done: 1, total: 4 },
    model: 'fake/one',
  });
  const id = started.id.split('.')[1];
  expect(await box.sshd.shell(`tmux -L lol capture-pane -p -t ${id}`)).toContain('from my profile');
  while ((await box.sshd.read(`.lol/web/${id}/line`)) !== null) await Bun.sleep(5);
});

test('nothing in a folder, a model or a line is ever run', async () => {
  await using box = await startBox();
  const evil = `a'b "$(touch owned1)" #{pane_id} #(touch owned2) ;touch owned3`;
  await box.sshd.shell(`mkdir -p "$HOME/workspace/x/"${`'${evil.replaceAll("'", `'\\''`)}'`}`);
  const line = `it's "$(touch owned4)" \`touch owned5\` \\ \n second line %s 🚀`;
  const session = await box.sessions.start({
    dir: `~/workspace/x/${evil}`,
    kind: 'lol',
    model: `m'; touch owned6 #`,
    line,
  });
  await box.until(session.id, 'idle');
  await box.sessions.talk.say(session.id, `$(touch owned7)'"`);
  await box.sessions.talk.say(session.id, 'finish');
  await box.until(session.id, 'done');
  const heard = ((await box.sshd.read('lol-heard')) ?? '').trim().split('\n');
  expect(heard.map((each) => JSON.parse(each).text)).toEqual([line, `$(touch owned7)'"`, 'finish']);
  expect(await box.sshd.read('lol-args')).toBe(`-m m'; touch owned6 #\n`);
  expect(await box.sshd.shell('find . -name "owned*"')).toBe('');
});

test('a third one waits, and starts when a place is free', async () => {
  await using box = await startBox();
  const start = (n: number) => box.sessions.start({ dir: DIR, kind: 'lol', line: `/goal ${n}` });
  const one = await start(1);
  const two = await start(2);
  await box.until(one.id, 'working');
  await box.until(two.id, 'working');
  const three = await start(3);
  expect(three.state).toBe('queued');
  await expect(box.sessions.talk.say(three.id, 'hello')).rejects.toThrow('queue');
  expect(() => box.sessions.tmux(three.id)).toThrow('queue');

  // One that asks a person takes no place.
  await box.sessions.talk.say(one.id, 'ask me');
  await box.until(three.id, 'working');
});

test('a queued one that somebody will not wait for starts over the limit, once', async () => {
  await using box = await startBox();
  box.limit = 1;
  const start = (n: number) => box.sessions.start({ dir: DIR, kind: 'lol', line: `/goal ${n}` });
  const one = await start(1);
  await box.until(one.id, 'working');
  const [two, three] = [await start(2), await start(3)];
  expect([two.state, three.state]).toEqual(['queued', 'queued']);
  const now = await Promise.all([box.sessions.resume(two.id), box.sessions.resume(two.id)]);
  // 'starting', or what it says itself where the answer took longer than its start.
  expect(now.map((each) => each.state)).not.toContain('queued');
  await box.until(two.id, 'working');
  expect(((await box.sshd.read('lol-args')) ?? '').split('\n')).toHaveLength(3);
  // Two work now, with a limit of one: the end of one makes no place yet.
  await box.sessions.end(one.id);
  await box.until(two.id, 'working');
  expect(box.sessions.list().find((each) => each.id === three.id)?.state).toBe('queued');
  await box.sessions.end(two.id);
  await box.until(three.id, 'working');
});

test('lol that dies with work left goes on by itself, three times and no more', async () => {
  await using box = await startBox();
  const { id } = await box.sessions.start({ dir: DIR, kind: 'lol', line: '/goal long work' });
  await box.until(id, 'working');
  for (let i = 1; i <= 3; i += 1) {
    const { changedAt } = await box.until(id, 'working');
    await box.sessions.talk.say(id, 'die');
    const back = await box.until(id, (s) => s.state === 'working' && s.changedAt > changedAt);
    expect(back.goal).toBe('gone on');
    expect(back.reason).toBe('lol was cut off in the middle of its work. It goes on by itself.');
    expect(await box.sshd.read(`.lol/web/${id.split('.')[1]}/tries`)).toBe(`${i}\n`);
  }
  await box.sessions.talk.say(id, 'die');
  const ended = await box.until(id, 'ended');
  expect(ended.reason).toContain('3 times before');
  expect(ended.unseen).toBe(true);
  expect(await box.sshd.read('lol-args')).toBe(`\n${'--resume=id:83\n'.repeat(3)}`);

  // A person may, and that counts anew.
  expect((await box.sessions.resume(id)).state).toBe('starting');
  await box.until(id, 'working');
});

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

test('on a server so slow that a start takes seconds, one death is one restart', async () => {
  await using box = await startBox();
  // The process of the window is there at once, but only later what it is to be.
  await box.sshd.write(
    'bin/bash',
    '#!/bin/sh\n[ -e ~/slow ] && case $1 in */web/run) sleep 3 ;; esac\nexec /bin/bash "$@"\n',
    0o755,
  );
  const { id } = await box.sessions.start({ dir: DIR, kind: 'lol', line: '/goal long work' });
  const { changedAt } = await box.until(id, 'working');
  await box.sshd.write('slow', '');
  await box.sessions.talk.say(id, 'die');
  await box.until(id, (s) => s.state === 'working' && s.changedAt > changedAt);
  expect(await box.sshd.read(`.lol/web/${id.split('.')[1]}/tries`)).toBe('1\n');
  expect(await box.sshd.read('lol-args')).toBe('\n--resume=id:83\n');
});

test('a start whose name is taken there says so, and ends nothing', async () => {
  await using box = await startBox();
  const { id } = await box.sessions.start({ dir: DIR, kind: 'lol' });
  await box.until(id, 'idle');
  await box.sessions.talk.say(id, 'die');
  await box.until(id, 'ended');
  const name = id.split('.')[1];
  await box.sshd.shell(`tmux -L lol new-session -d -s ${name} sleep 100`);
  expect(await box.sessions.resume(id)).toMatchObject({
    state: 'ended',
    reason: expect.stringContaining('duplicate session'),
  });
  expect(await box.sshd.shell(`tmux -L lol has-session -t =${name} && echo there`)).toBe('there\n');
});

test('a resume waits until the lol of before is really gone', async () => {
  await using box = await startBox();
  const { id } = await box.sessions.start({ dir: DIR, kind: 'lol', line: '/goal x' });
  await box.until(id, 'working');
  const dir = `${box.sshd.home}/.lol/web/${id.split('.')[1]}`;
  // One that outlives its window for a moment, as lol does while it tidies up. It writes its number
  // itself, as lol does: written for it, it could stand there before the process is what it is to be.
  await box.sshd.write(
    'outlives',
    `sed -i 's/"pid":[0-9]*/"pid":'"$$/" ${dir}/state.json; echo $$ >~/old; exec sleep 1.5\n`,
  );
  await box.sshd.shell(`
    LOL_LINK=${dir} setsid bash ~/outlives >/dev/null 2>&1 &
    until [ -s ~/old ]; do sleep 0.01; done
    kill -9 $(cat ${dir}/pid)`);
  await box.until(id, (s) => s.goal === 'gone on');
  expect(await box.sshd.shell('kill -0 $(cat ~/old) 2>&1 || echo gone')).toContain('gone');
});

test('nothing goes before the first line', async () => {
  await using box = await startBox();
  const { id } = await box.sessions.start({ dir: DIR, kind: 'lol' });
  await box.until(id, 'idle');
  const line = `.lol/web/${id.split('.')[1]}/line`;
  await box.sshd.write(line, 'still on its way');
  const said = box.sessions.talk.say(id, 'second');
  await box.line.run('sleep 0.3');
  expect(await box.sshd.read('lol-heard')).toBeNull();
  await box.sshd.shell(`rm ${line}`);
  await said;
  await box.sshd.ends('lol-heard', '"second"}\n');
});

test('lol that cannot begin says why, and is not started again', async () => {
  await using box = await startBox();
  await box.sshd.write('lol_fake_fails', '');
  const { id } = await box.sessions.start({ dir: DIR, kind: 'lol', line: '/goal x' });
  const ended = await box.until(id, 'ended');
  expect(ended.reason).toBe('no provider: run `lol init`');
  await expect(box.sessions.talk.say(id, 'hello')).rejects.toThrow('does not run here');
  expect(await box.sshd.read('lol-args')).toBe('\n');
});

test('without lol there the page gets what the shell said', async () => {
  await using box = await startBox({ lol: false });
  const { id } = await box.sessions.start({ dir: DIR, kind: 'lol' });
  expect((await box.until(id, 'ended')).reason).toContain('lol is not installed');
});

test('questions are answered with one of their options', async () => {
  await using box = await startBox();
  const { id } = await box.sessions.start({ dir: DIR, kind: 'lol', line: 'ask me' });
  const asking = await box.until(id, 'asking');
  expect(asking.unseen).toBe(true);
  expect(asking.ask?.questions[0]).toEqual({ q: 'Which?', options: ['this', 'that'] });
  await expect(box.sessions.talk.answer(id, [2])).rejects.toThrow('one of its answers');
  await expect(box.sessions.talk.answer(id, [0, 0])).rejects.toThrow('one of its answers');
  await box.sessions.talk.answer(id, [1]);
  await box.sessions.talk.esc(id);
  box.sessions.seen(id);
  expect((await box.until(id, (s) => !s.unseen)).state).toBe('asking');
  await box.sshd.ends('lol-heard', '{"t":"answer","picks":[1]}\n{"t":"esc"}\n');
});

test('closing sends /exit, takes the shells beside it along, and frees the place', async () => {
  await using box = await startBox();
  const lol = await box.sessions.start({ dir: DIR, kind: 'lol', line: '/goal x' });
  await box.until(lol.id, 'working');
  const shell = await box.sessions.start({ dir: '~', kind: 'shell', beside: lol.id });
  expect(shell).toMatchObject({ state: 'idle', beside: lol.id, name: '~', unseen: false });
  await expect(box.sessions.talk.say(shell.id, 'ls')).rejects.toThrow('plain terminal');
  await box.sessions.end(lol.id);
  expect(box.gone.toSorted()).toEqual([lol.id, shell.id].toSorted());
  expect(box.sessions.list()).toEqual([]);
  expect(await box.sshd.read('lol-heard')).toEndWith('{"t":"line","text":"/exit"}\n');
  expect(await box.sshd.shell('tmux -L lol ls 2>&1')).not.toContain(': 1 windows');
  await expect(box.sessions.end(lol.id)).rejects.toThrow('not there any more');
});

/** Types a line into a shell there, as a terminal of the page would. */
const type = (box: TestBox, id: string, line: string) =>
  box.sshd.shell(`tmux -L lol send-keys -t ${id.split('.')[1]} ${quote(line)} Enter`);

test('a shell is named by where it is now and by what runs in front', async () => {
  await using box = await startBox();
  const odd = `it's "odd" \\ {"t":"gone"}`;
  await box.sshd.shell(`mkdir -p ${quote(odd)}`);
  const { id } = await box.sessions.start({ dir: '~', kind: 'shell' });
  const at = await box.until(id, (s) => s.runs === null);
  expect(at.name).toBe('~');
  await type(box, id, `cd ${quote(odd)}`);
  expect((await box.until(id, (s) => s.name === odd)).dir).toBe(`${box.sshd.home}/${odd}`);
  await type(box, id, 'cd ~/workspace/acme/shop && sleep 100');
  expect(await box.until(id, (s) => s.runs === 'sleep')).toMatchObject({ name: 'acme/shop' });
  // A script of the shell's own kind is work too: nobody may take it for the prompt.
  await box.sshd.write('work.sh', 'sleep 100; true\n');
  await box.sshd.shell(`tmux -L lol send-keys -t ${id.split('.')[1]} C-c`);
  await box.until(id, (s) => s.runs === null);
  await type(box, id, 'bash ~/work.sh');
  await box.until(id, (s) => s.runs === 'bash');
  // A relay that starts anew knows it again.
  await box.again();
  await box.until(id, (s) => s.runs === 'bash' && s.name === 'acme/shop');
});

test('a split starts where the other one is now, and neither ends with the other', async () => {
  await using box = await startBox();
  const lol = await box.sessions.start({ dir: DIR, kind: 'lol' });
  const first = await box.sessions.start({ dir: '~', kind: 'shell', beside: lol.id });
  await type(box, first.id, 'mkdir -p deep/er && cd deep/er && touch there');
  while ((await box.sshd.read('deep/er/there')) === null) await Bun.sleep(5);
  const like = { dir: '~', kind: 'shell', like: first.id } as const;
  const split = await box.sessions.start({ ...like, beside: first.id });
  expect(split).toMatchObject({ name: 'deep/er', beside: lol.id });
  // Its folder is gone meanwhile: the one that was given is taken.
  await box.sshd.shell('rm -r deep');
  expect((await box.sessions.start(like)).name).toBe('~');
  await type(box, first.id, 'exit');
  await box.untilGone(first.id);
  expect(box.gone).toEqual([first.id]);
});

test('a shell that broke is off the list, and a new one starts where it was', async () => {
  await using box = await startBox();
  const { id } = await box.sessions.start({ dir: '~', kind: 'shell' });
  await type(box, id, 'cd workspace/acme/shop');
  const { dir } = await box.until(id, ({ name }) => name === 'acme/shop');
  await box.sessions.end(id);
  const again = await box.sessions.start({ dir, kind: 'shell', like: id });
  expect(again.name).toBe('acme/shop');
});

test('a split of a shell whose folder was deleted starts at home', async () => {
  await using box = await startBox();
  const { id } = await box.sessions.start({ dir: '~', kind: 'shell' });
  await type(box, id, 'mkdir deep && cd deep && rmdir ../deep');
  const { dir } = await box.until(id, (session) => session.dir.includes('deleted'));
  const like = { dir, kind: 'shell', like: id } as const;
  expect((await box.sessions.start(like)).name).toBe('~');
  await box.sessions.end(id);
  expect((await box.sessions.start(like)).name).toBe('~');
  // Without one to go by, the folder was somebody's choice.
  await expect(box.sessions.start({ dir, kind: 'shell' })).rejects.toThrow('not on the server');
});

test('a start under an id that is there already leaves that session as it is', async () => {
  await using box = await startBox();
  const run = spyOn(box.line, 'run');
  const { id } = await box.sessions.start({ dir: DIR, kind: 'lol', line: '/goal x' });
  await box.until(id, 'working');
  const again = run.mock.calls.find(([, options]) => options?.args?.[0] === 'new');
  if (again === undefined) return expect.unreachable();
  expect((await box.line.run(...again)).code).toBe(1);
  expect(await box.sshd.read(`.lol/web/${id.split('.')[1]}/meta.json`)).toContain('/goal x');
  expect((await box.until(id, 'working')).goal).toBe('working');
});

test('a folder may be named with any sign there is', async () => {
  await using box = await startBox();
  const name = 'a\tb\u0001c"d\\e';
  await box.sshd.shell(`mkdir -p ${quote(name)}/${quote(name)}`);
  const { id } = await box.sessions.start({ dir: `~/${name}`, kind: 'shell' });
  const pid = async () => (await box.sshd.read(`.lol/web/${id.split('.')[1]}/pid`)) !== null;
  while (!(await pid())) await Bun.sleep(5);
  await box.until(id, (session) => session.runs === null && session.name === name);
  await type(box, id, 'cd *');
  await box.until(id, (session) => session.name === `${name}/${name}`);
  // A new relay knows it from what is written there.
  const [known] = (await box.again()).list();
  expect(known?.dir).toBe(`${box.sshd.home}/${name}/${name}`);
  // tmux writes the rarer ones out by itself, but not a tab.
  const work = 'a\tb"c\\d';
  await box.sshd.shell(
    `mkdir ${quote(work)} && tmux new-session -d -s work -c "$HOME"/${quote(work)}`,
  );
  const theirs = (await box.again()).list().find(({ external }) => external);
  expect(theirs).toMatchObject({ name: work, goal: 'work', runs: null });
  // The list has a line for each, so a line break ends the name there; the box itself knows better.
  await box.sshd.shell(
    `mkdir up $'up\\ndown' && tmux new-session -d -s two -c "$HOME"/$'up\\ndown'`,
  );
  const sessions = await box.again();
  const two = sessions.list().find(({ goal }) => goal === 'two');
  expect(two?.name).toBe('up');
  const split = await sessions.start({ dir: '~/up', kind: 'shell', like: two?.id ?? '' });
  expect(split.name).toBe('up\ndown');
});

test('a tmux that stands still holds up nobody', async () => {
  await using box = await startBox();
  await box.sshd.shell('tmux new-session -d -s work');
  const sessions = await box.again();
  const theirs = sessions.list().find(({ external }) => external)?.id ?? '';
  const stand = async (tmux: string): Promise<Disposable> => {
    const pid = Number(await box.sshd.shell(`${tmux} display-message -p '#{pid}'`));
    process.kill(pid, 'SIGSTOP');
    return { [Symbol.dispose]: () => void process.kill(pid, 'SIGCONT') };
  };
  {
    using _ = await stand('tmux');
    const shell = { dir: '~', kind: 'shell' } as const;
    const both = [sessions.start({ ...shell, like: theirs }), sessions.start(shell)];
    expect((await Promise.all(both)).map(({ name }) => name)).toEqual(['~', '~']);
  }
  using _ = await stand('tmux -L lol');
  await expect(sessions.start({ dir: '~', kind: 'shell' })).rejects.toThrow('does not answer');
  // A task waits in the queue, with nothing of it lost.
  const task = await sessions.start({ dir: DIR, kind: 'lol', line: '/goal x' });
  expect(task.state).toBe('queued');
});

test('a server that answers with anything but a folder is not believed', async () => {
  const folder = `/${'a'.repeat(250_000)}`;
  for (const out of [`\n${folder}`, `queued\n${folder}`, '\nelsewhere', '']) {
    const kept = new Map<string, string>();
    const told: string[] = [];
    const sessions = new Sessions({
      box: 'b1',
      notes: makeNotes(kept),
      limit: () => 2,
      model: () => null,
      run: () => Promise.resolve({ code: 0, out, err: '' }),
      keep: () => true,
      poke: () => undefined,
      changed: (session) => void told.push(JSON.stringify(session)),
      gone: () => undefined,
    });
    expect((await sessions.start({ dir: '/srv/shop', kind: 'lol' })).dir).toBe('/srv/shop');
    expect([...kept.values(), ...told].join('').length).toBeLessThan(2000);
  }
});

test('all a server says of its sessions is counted, and let go with them', () => {
  let bytes = 0;
  const sessions = new Sessions({
    box: 'b1',
    notes: makeNotes(),
    limit: () => 2,
    model: () => null,
    run: () => Promise.reject(new Error('not asked')),
    keep: (more) => {
      bytes += more;
      return bytes <= 10_000;
    },
    poke: () => undefined,
    changed: () => undefined,
    gone: () => undefined,
  });
  const other = { name: 'work', path: '/srv', cmd: 'vim', began: 1000 };
  expect(sessions.hear({ t: 'others', list: [other] }, 4000)).toBe(true);
  expect(sessions.hear({ t: 'others', list: [] }, 100)).toBe(true);
  expect(bytes).toBe(100);
  expect(sessions.hear({ t: 'front', id: 'nobody', dir: '/srv', runs: null }, 4000)).toBe(true);
  expect(bytes).toBe(100);
  expect(sessions.hear({ t: 'others', list: [other] }, 20_000)).toBe(false);
});

test('a shell the user leaves is off the list by itself', async () => {
  await using box = await startBox();
  const { id } = await box.sessions.start({ dir: '~', kind: 'shell' });
  await box.until(id, 'idle');
  await box.sshd.shell(`tmux -L lol send-keys -t ${id.split('.')[1]} exit Enter`);
  await box.untilGone(id);
});

test('a new relay finds what the old one started, and tmux sessions of the user', async () => {
  await using box = await startBox();
  const lol = await box.sessions.start({ dir: DIR, kind: 'lol', line: '/goal x' });
  await box.until(lol.id, 'working');
  await box.sshd.shell(`tmux new-session -d -s "it's my work" -c "$HOME/workspace"`);
  const sessions = await box.again();
  const [ours, other] = sessions.list();
  expect(ours).toMatchObject({ id: lol.id, state: 'working', goal: 'working' });
  expect(other).toMatchObject({ external: true, goal: "it's my work", name: 'workspace' });
  expect(sessions.tmux(other?.id ?? '')).toEqual({ name: "it's my work", ours: false });
  const beside = await sessions.start({ dir: '~', kind: 'shell', like: other?.id ?? '' });
  expect(beside.name).toBe('workspace');
  // Nothing of ours is in it, so there is no agent to talk to.
  await expect(sessions.talk.say(other?.id ?? '', 'hi')).rejects.toThrow('not started from here');
});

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
  const { id } = await box.sessions.start({ dir: DIR, kind: 'shell' });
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
