import { afterAll, expect, setDefaultTimeout, test } from 'bun:test';
import { problemIn } from '../problem';
import common from './scripts/common.sh' with { type: 'text' };
import into from './scripts/into.sh' with { type: 'text' };
import sayScript from './scripts/say.sh' with { type: 'text' };
import type { Ran } from './ssh/line';
import { failed } from './talk';
import { startBox, type TestBox } from './testing/box';
import { closeLeft } from './testing/sshd';

setDefaultTimeout(120_000);
afterAll(closeLeft);

/** A lol that has read `hold`, and reads nothing more until `go`. */
const holding = async (box: TestBox) => {
  const { id } = await box.sessions.start({ dir: '~/workspace/acme/shop', kind: 'lol' });
  await box.until(id, 'idle');
  await box.sessions.talk.say(id, 'hold');
  await heard(box, 1);
  const short = id.split('.')[1] ?? '';
  return {
    id,
    /** Writes as a page would, but gives up after a second. */
    put: async (line: string, bytes = Buffer.byteLength(line)) => {
      const args = [short, String(bytes), '1'];
      return (await box.line.run(common + into + sayScript, { args, input: line })).code;
    },
    /** Somebody writes right now. */
    writing: async () => {
      const look = `flock -n .lol/web/${short}/.in true && echo free`;
      while ((await box.sshd.shell(`${look} || true`)) !== '') await Bun.sleep(5);
    },
    go: () => box.sshd.write('lol-go', ''),
  };
};

/** What lol has read, once it is so many lines; what it refused begins with `refused`. */
const heard = async (box: TestBox, count: number): Promise<string[]> => {
  for (;;) {
    const lines = ((await box.sshd.read('lol-heard')) ?? '').split('\n').slice(0, -1);
    if (lines.length >= count) {
      return lines.map((line) => (line.startsWith('refused') ? 'refused' : JSON.parse(line).text));
    }
    await Bun.sleep(5);
  }
};

const lineOf = (text: string): string => JSON.stringify({ t: 'line', text });

test('a line given up in the middle is refused by lol, and the next one is whole', async () => {
  await using box = await startBox();
  const lol = await holding(box);
  expect(await lol.put(lineOf('a'.repeat(100_000)))).toBe(7);
  await lol.go();
  await box.sessions.talk.say(lol.id, 'next');
  expect(await heard(box, 3)).toEqual(['hold', 'refused', 'next']);
});

test('a line that lacks only its end when the writer gives up is not sent off by the next one', async () => {
  await using box = await startBox();
  const lol = await holding(box);
  // With the line end before it, it fills the 64 KiB of the FIFO to the last byte.
  const line = lineOf('a'.repeat(65_535 - lineOf('').length));
  expect(line.length).toBe(65_535);
  expect(await lol.put(line)).toBe(7);
  await lol.go();
  await box.sessions.talk.say(lol.id, 'next');
  expect(await heard(box, 3)).toEqual(['hold', 'refused', 'next']);
});

test('a line whose rest is lost with the connection never gets to lol', async () => {
  await using box = await startBox();
  const lol = await holding(box);
  await lol.go();
  const line = lineOf('delete nothing');
  expect(await lol.put(line.slice(0, 20), line.length)).toBe(8);
  await box.sessions.talk.say(lol.id, 'next');
  expect(await heard(box, 2)).toEqual(['hold', 'next']);
});

test('two pages that send long lines while lol does not read: both wait, and arrive whole', async () => {
  await using box = await startBox();
  const lol = await holding(box);
  const other = await box.again();
  const [one, two] = ['a'.repeat(100_000), 'é'.repeat(50_000)];
  let done = 0;
  const said = Promise.all(
    [box.sessions.talk.say(lol.id, one), other.talk.say(lol.id, two)].map((each) =>
      each.then(() => {
        done += 1;
      }),
    ),
  );
  await lol.writing();
  expect(done).toBe(0);
  await lol.go();
  await said;
  expect((await heard(box, 3)).toSorted()).toEqual([one, 'hold', two].toSorted());
});

test('what is said while lol is still starting waits for it', async () => {
  await using box = await startBox();
  await box.sshd.write('lol-slow', '');
  const { id } = await box.sessions.start({ dir: '~/workspace/acme/shop', kind: 'lol' });
  const said = box.sessions.talk.say(id, 'early');
  said.catch(() => undefined); // looked at below
  await box.line.run('sleep 0.5');
  expect(await Promise.race([said.then(() => 'said'), 'waits'])).toBe('waits');
  await box.sshd.shell('rm lol-slow');
  await said;
  expect(await heard(box, 1)).toEqual(['early']);
});

test('where no lol reads any more the answer comes at once', async () => {
  await using box = await startBox();
  const lol = await holding(box);
  await lol.go();
  await box.sessions.talk.say(lol.id, 'die');
  await box.until(lol.id, (session) => session.state !== 'idle');
  expect(await lol.put(lineOf('hello'))).toBe(3);
});

test('what a script could not do is said in words, and a full disk whatever its code is', () => {
  const said = (code: number, err = '') => problemIn(failed({ code, out: '', err } as Ran));
  const codes = [3, 4, 5, 7, 8, 9, 75].map((code) => said(code)?.code);
  expect(codes).toEqual([
    'not_found',
    'no_dir',
    'no_tmux',
    'not_taken',
    'offline',
    'not_ready',
    'busy',
  ]);
  expect(said(1, 'tee: in: No space left on device')).toMatchObject({ code: 'disk_full' });
  expect(said(12)?.message).toBe('It ended with 12.');
  expect(said(12, 'why')?.message).toBe('why');
});
