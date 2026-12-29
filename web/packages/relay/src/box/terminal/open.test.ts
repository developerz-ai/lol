import { afterAll, expect, setDefaultTimeout, test } from 'bun:test';
import { Duplex } from 'node:stream';
import type { TermEnd, Terminal } from '../port';
import type { Line } from '../ssh/line';
import { startBox, type TestBox } from '../testing/box';
import { closeLeft } from '../testing/sshd';
import { openTerminal } from './open';
import { WINDOW } from './pace';

setDefaultTimeout(120_000);
afterAll(closeLeft);

const encoder = new TextEncoder();

const watch = () => {
  let text = '';
  const ends: TermEnd[] = [];
  let wake = (): void => undefined;
  let tell = (_bytes: number): void => undefined;
  const wait = async (done: () => boolean): Promise<void> => {
    while (!done()) {
      await new Promise<void>((resolve) => {
        wake = resolve;
      });
    }
  };
  return {
    data: (bytes: Uint8Array) => {
      text += new TextDecoder().decode(bytes);
      wake();
      tell(text.length);
    },
    end: (how: TermEnd) => {
      ends.push(how);
      wake();
    },
    ends,
    text: () => text,
    shows: (part: string) => wait(() => text.includes(part)),
    holds: (bytes: number) => wait(() => text.length > bytes),
    /** From now on it says what it has drawn, at once. */
    tells: (to: (bytes: number) => void) => {
      tell = to;
      tell(text.length);
    },
    over: () => wait(() => ends.length > 0),
  };
};

/** Typed at a prompt: says so once the terminal is that wide. */
const wide = (cols: number): Uint8Array =>
  encoder.encode(
    `until [ $(tput cols) = ${cols} ]; do sleep 0.05; done; echo wide $((${cols} * 10))\r`,
  );

const shell = async (box: TestBox) => {
  const { id } = await box.sessions.start({ dir: '~', kind: 'shell' });
  return { id, target: box.sessions.tmux(id) };
};

test('a lost connection ends a terminal with its reason, a closed one without a word', async () => {
  await using box = await startBox();
  const { target } = await shell(box);
  const [lost, closed] = [watch(), watch()];
  await openTerminal(box.line, target, 80, 24, lost);
  const second = await openTerminal(box.line, target, 80, 24, closed);
  second.close();
  await lost.shows('$');
  box.sshd.cut();
  await lost.over();
  expect(lost.ends).toEqual([
    { why: { code: 'offline', message: 'The connection to the server was lost.' } },
  ]);
  expect(closed.ends).toEqual([]);
});

test("one of the user's own tmux that is not there says that, and is not just over", async () => {
  await using box = await startBox();
  const [none, other] = [watch(), watch()];
  await openTerminal(box.line, { name: 'work', ours: false }, 80, 24, none);
  await none.over();
  await box.sshd.shell('tmux new-session -d -s worker');
  await openTerminal(box.line, { name: 'work', ours: false }, 80, 24, other);
  await other.over();
  const why = { code: 'not_found', message: 'This tmux session is not there any more.' };
  expect([none.ends, other.ends]).toEqual([[{ why }], [{ why }]]);
  // Left by its own key it goes on without us.
  const left = watch();
  const term = await openTerminal(box.line, { name: 'worker', ours: false }, 80, 24, left);
  await left.shows('$');
  // As a person types them: keys less than a millisecond apart are text that was pasted to tmux.
  term.write(encoder.encode('\x02'));
  await Bun.sleep(50);
  term.write(encoder.encode('d'));
  await left.over();
  expect(left.ends).toEqual([{}]);
  expect(await box.sshd.shell(`tmux list-sessions -F '#{session_name}'`)).toBe('worker\n');
});

test('what is typed gets there, and what scrolled by before is in the scrollback', async () => {
  await using box = await startBox();
  const { target } = await shell(box);
  const first = watch();
  const term = await openTerminal(box.line, target, 80, 24, first);
  await first.shows('$');
  term.write(encoder.encode('seq 1 200\r'));
  term.write(wide(80));
  await first.shows('wide 800');
  term.resize(120, 30);
  term.write(wide(120));
  await first.shows('wide 1200');

  const late = watch();
  await openTerminal(box.line, target, 60, 20, late);
  await late.shows('wide 1200');
  const lines = late.text().split(/ *\r\n/);
  for (const n of [1, 100, 200]) expect(lines).toContain(String(n));
});

test('the end of the shell is the end of its terminal, with its code', async () => {
  await using box = await startBox();
  for (const code of [0, 3]) {
    const { target } = await shell(box);
    const page = watch();
    const term = await openTerminal(box.line, target, 80, 24, page);
    await page.shows('$');
    term.write(encoder.encode(`exit ${code}\r`));
    await page.over();
    expect(page.ends).toEqual([{ code }]);
  }
});

test('a session that somebody closes ends its terminals without a code', async () => {
  await using box = await startBox();
  const { id, target } = await shell(box);
  const page = watch();
  await openTerminal(box.line, target, 80, 24, page);
  await page.shows('$');
  await box.sessions.end(id);
  await page.over();
  expect(page.ends).toEqual([{}]);
});

test("somebody's own tmux session is shown as they have it", async () => {
  await using box = await startBox();
  await box.sshd.shell(`tmux new-session -d -s "it's mine" -x 80 -y 24`);
  const page = watch();
  const term = await openTerminal(box.line, { name: "it's mine", ours: false }, 90, 20, page);
  await page.shows("it's"); // in their status bar
  term.write(wide(90));
  await page.shows('wide 900');
  term.resize(70, 20);
  term.write(wide(70));
  await page.shows('wide 700');
  await box.sshd.shell('tmux kill-session');
  await page.over();
  expect(page.ends).toEqual([{}]);
});

test('a paused terminal tells nothing until it goes on', async () => {
  await using box = await startBox();
  const { target } = await shell(box);
  const page = watch();
  const term = await openTerminal(box.line, target, 80, 24, page);
  await page.shows('$');
  term.pause();
  const before = page.text();
  term.write(encoder.encode('echo $((40 + 2))$((1 + 1))\r'));
  await box.line.run('true');
  expect(page.text()).toBe(before);
  term.resume();
  await page.shows('422');
});

test('a page that is behind gets no more than a window, and in the end the end', async () => {
  await using box = await startBox();
  const { target } = await shell(box);
  const page = watch();
  const term = await openTerminal(box.line, target, 80, 24, page);
  await page.shows('$');
  term.seen(page.text().length);
  term.write(encoder.encode('seq 1000000 1600000; echo end$((1 + 1))\r'));
  await page.holds(WINDOW);
  // The program stands still now, as in any terminal nobody reads. These would let megabytes by.
  for (let i = 0; i < 20; i++) await box.line.run('true');
  // What one read of the pipe brings may be over it.
  expect(page.text().length).toBeLessThan(WINDOW * 1.5);
  page.tells(term.seen);
  await page.shows('end2');
});

test('a terminal whose server takes nothing in ends and says why', async () => {
  await using box = await startBox();
  const { target } = await shell(box);
  const paste = async (term: Terminal, seen: ReturnType<typeof watch>): Promise<void> => {
    for (let i = 0; i < 1000 && seen.ends.length === 0; i++) {
      term.write(new Uint8Array(64 * 1024).fill(120));
      await new Promise((resolve) => setImmediate(resolve));
    }
    expect(seen.ends).toMatchObject([{ why: { code: 'stuck' } }]);
  };
  const seen = watch();
  const ours = await openTerminal(box.line, target, 80, 24, seen);
  await seen.shows('$');
  // tmux itself stands still, as on a server that is out of memory.
  const list = `tmux -L lol list-clients -t ${target.name} -F '#{client_pid}'`;
  const pid = (await box.sshd.shell(list)).trim();
  expect(pid).toMatch(/^[1-9][0-9]+$/); // 0 would be this test itself
  await box.sshd.shell(`kill -STOP ${pid}`);
  try {
    await paste(ours, seen);
  } finally {
    await box.sshd.shell(`kill -CONT ${pid} || true`);
  }

  const channel = Object.assign(new Duplex({ read: () => undefined, write: () => undefined }), {
    close: () => channel.destroy(),
  });
  const line = { terminal: async () => channel } as unknown as Line;
  const other = watch();
  await paste(await openTerminal(line, { name: 'theirs', ours: false }, 80, 24, other), other);
  expect(channel.destroyed).toBe(true);
});
