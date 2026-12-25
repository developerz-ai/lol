import { afterAll, expect, setDefaultTimeout, test } from 'bun:test';
import type { LinkEvent } from '@web/protocol';
import { earlier, Following } from './events';
import { testLine } from './testing/line';
import { closeLeft, type Sshd, startSshd } from './testing/sshd';

setDefaultTimeout(30_000);
afterAll(closeLeft);

const FILE = '.lol/web/one/events.jsonl';
const say = (n: number, text = ''): string => `${JSON.stringify({ at: n, t: 'say', text })}\n`;
const append = (sshd: Sshd, text: string) =>
  sshd.shell(`printf %s ${`'${text.replaceAll("'", `'\\''`)}'`} >>${FILE}`);

const sinkOf = () => {
  const got: { from: number; to: number; events: readonly LinkEvent[] }[] = [];
  let wake = (): void => undefined;
  return {
    got,
    ats: () => got.flatMap((part) => part.events.map((event) => event.at)),
    events: (from: number, to: number, events: readonly LinkEvent[]) => {
      got.push({ from, to, events });
      wake();
    },
    /** Waits until so many events have come. */
    until: async function (count: number) {
      while (this.ats().length < count) {
        await new Promise<void>((resolve) => {
          wake = resolve;
        });
      }
      return this.ats();
    },
  };
};

const start = async (text: string) => {
  const sshd = await startSshd();
  await sshd.write(FILE, text);
  const box = testLine(sshd);
  box.line.open();
  await box.next();
  return {
    sshd,
    line: box.line,
    box,
    [Symbol.asyncDispose]: async () => {
      box[Symbol.dispose]();
      await sshd[Symbol.asyncDispose]();
    },
  };
};

test('a connection that is cut in the middle of a line loses no event and brings none twice', async () => {
  const [one, two, three] = [say(1), say(2, 'zwölf 🚀'), say(3)];
  const half = Buffer.from(two).subarray(0, 40);
  await using at = await start(one);
  const sink = sinkOf();
  const following = new Following(at.line, 'one', undefined, sink);
  await following.connect();
  expect(await sink.until(1)).toEqual([1]);
  // Half of the second line is over the wire when it breaks.
  await Bun.write(`${at.sshd.home}/half`, half);
  await at.sshd.shell(`cat half >>${FILE}`);
  await at.line.run('true');
  at.sshd.cut();
  expect(await at.box.next()).toBe('down offline');
  await Bun.write(`${at.sshd.home}/rest`, Buffer.from(two).subarray(40));
  await at.sshd.shell(`cat rest >>${FILE}`);
  await append(at.sshd, three);
  expect(await at.box.next()).toBe('up key');
  await following.connect();
  expect(await sink.until(3)).toEqual([1, 2, 3]);
  // Each part starts where the one before it ended.
  let end = 0;
  for (const part of sink.got) {
    expect(part.from).toBe(end);
    end = part.to;
  }
  expect(end).toBe(Buffer.byteLength(one + two + three));
  following.close();
});

test('a long file comes from its last part, with the todo list as it was before that', async () => {
  const todo = { at: 5, t: 'todo', items: [{ text: 'first', state: 'done' }] };
  const lines = [
    `${JSON.stringify({ ...todo, items: [] })}\n`,
    `${JSON.stringify(todo)}\n`,
    // A model can write anything, also what looks like the list.
    say(6, '{"t":"todo","items":[]}'),
    ...Array.from({ length: 900 }, (_, i) => say(100 + i, 'x'.repeat(1000))),
  ];
  const text = lines.join('');
  await using at = await start(text);
  const sink = sinkOf();
  const following = new Following(at.line, 'one', undefined, sink);
  await following.connect();
  expect(following.todo).toEqual([{ text: 'first', state: 'done' }]);
  const size = Buffer.byteLength(text);
  expect(size - following.from).toBeLessThanOrEqual(400_000);
  expect(size - following.from).toBeGreaterThan(398_000);
  while (sink.got.at(-1)?.to !== size) await sink.until(sink.ats().length + 1);
  expect(sink.ats().at(-1)).toBe(999);

  // And back, page by page, to the beginning, without a hole.
  let before = following.from;
  let first = sink.ats()[0] ?? 0;
  while (before > 0) {
    const page = await earlier(at.line, 'one', before);
    expect(page.from).toBeLessThan(before);
    if (page.events.at(-1)?.t === 'say' && first > 100) {
      expect(page.events.at(-1)?.at).toBe(first - 1);
    }
    first = page.events[0]?.at ?? 0;
    before = page.from;
  }
  expect(first).toBe(5);
  following.close();
});

test('a new session of lol in the same place begins without a todo list', async () => {
  const todo = `${JSON.stringify({ at: 1, t: 'todo', items: [{ text: 'old', state: 'done' }] })}\n`;
  const session = `${JSON.stringify({ at: 2, t: 'session', id: '84' })}\n`;
  await using at = await start(todo + session + say(3));
  const from = Buffer.byteLength(todo + session);
  const following = new Following(at.line, 'one', from, sinkOf());
  await following.connect();
  expect(following.todo).toEqual([]);
  following.close();
  const before = new Following(at.line, 'one', Buffer.byteLength(todo), sinkOf());
  await before.connect();
  expect(before.todo).toEqual([{ text: 'old', state: 'done' }]);
  before.close();
});

test('from a byte the page has already, only what is new comes', async () => {
  await using at = await start(say(1) + say(2));
  const sink = sinkOf();
  const from = Buffer.byteLength(say(1));
  const following = new Following(at.line, 'one', from, sink);
  await following.connect();
  expect(following.from).toBe(from);
  expect(await sink.until(1)).toEqual([2]);
  following.close();
});

test('a line longer than a page is still a page', async () => {
  const long = say(2, 'y'.repeat(900_000));
  await using at = await start(say(1) + long + say(3));
  const page = await earlier(at.line, 'one', Buffer.byteLength(say(1) + long));
  expect(page.events.map((event) => event.at)).toEqual([1, 2]);
  await expect(earlier(at.line, 'none', 5)).rejects.toThrow('said nothing yet');
});

test('while paused nothing is told, and nothing is lost', async () => {
  await using at = await start(say(1));
  const sink = sinkOf();
  const following = new Following(at.line, 'one', undefined, sink);
  await following.connect();
  await sink.until(1);
  following.pause();
  await append(at.sshd, say(2));
  await at.line.run('true');
  expect(sink.ats()).toEqual([1]);
  following.resume();
  expect(await sink.until(2)).toEqual([1, 2]);
  following.close();
  expect(following.closed).toBe(true);
});

test('a run that writes on and on is read more slowly, and nothing of it is lost', async () => {
  await using at = await start(say(1));
  const sink = sinkOf();
  // It has had its share after the first bytes, and nobody gives it more in this test's time.
  let waits = 0;
  const taken: number[] = [];
  const budget = {
    take: (amount: number) => {
      taken.push(amount);
      return waits;
    },
  };
  const following = new Following(at.line, 'one', undefined, sink, { budget });
  await following.connect();
  await sink.until(1);
  waits = 1_000_000;
  const many = Array.from({ length: 2000 }, (_, i) => say(i + 2, 'x'.repeat(4000))).join('');
  await at.sshd.write('more', many);
  await at.sshd.shell(`cat more >>${FILE}`);
  await sink.until(2);
  // What was under way when it stopped may come; the eight megabytes do not.
  for (let i = 0; i < 5; i++) await at.line.run('true');
  expect(taken.reduce((sum, amount) => sum + amount, 0)).toBeLessThan(2_000_000);
  // A page that pauses and goes on does not get round it.
  following.pause();
  following.resume();
  for (let i = 0; i < 5; i++) await at.line.run('true');
  expect(sink.ats().length).toBeLessThan(500);
  following.close();

  const slow = sinkOf();
  const again = new Following(at.line, 'one', 0, slow, { budget: { take: () => 1 } });
  await again.connect();
  expect(await slow.until(2001)).toEqual(Array.from({ length: 2001 }, (_, i) => i + 1));
  again.close();
});

test('pages read back wait their turn once the budget is used up', async () => {
  await using at = await start(say(1));
  const taken: number[] = [];
  let wait = 0;
  const budget = {
    take: (amount: number) => {
      taken.push(amount);
      return wait;
    },
  };
  expect((await earlier(at.line, 'one', 100, budget)).events).toHaveLength(1);
  expect(taken[0]).toBe(0);
  expect(taken[1]).toBeGreaterThan(say(1).length);
  wait = 1_000_000;
  const late = earlier(at.line, 'one', 100, budget);
  const before = at.sshd.commands.length;
  await at.line.run('true');
  expect(at.sshd.commands.length).toBe(before + 1);
  expect(await Promise.race([late, 'waits'])).toBe('waits');
});
