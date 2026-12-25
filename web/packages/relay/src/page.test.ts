import { expect, test } from 'bun:test';
import type { Push } from '@web/protocol';
import type { Follow, Terminal } from './box/port';
import { FULL, Page } from './page';
import { caught } from './testing/caught';
import { vitals } from './testing/host';

const make = () => {
  const state = { buffered: 0, sent: [] as (string | Uint8Array)[], closed: '' };
  const page = new Page(
    {
      send: (data) => state.sent.push(data),
      buffered: () => state.buffered,
      close: (code, reason) => {
        state.closed = `${code} ${reason}`;
      },
    },
    0,
  );
  const kinds = () =>
    state.sent.map((data) => (typeof data === 'string' ? JSON.parse(data).t : 'bytes'));
  return { state, page, kinds };
};

const flow = () => {
  const calls: string[] = [];
  return {
    calls,
    from: 0,
    todo: [],
    pause: () => calls.push('pause'),
    resume: () => calls.push('resume'),
    close: () => calls.push('close'),
    write: () => {},
    resize: () => {},
    seen: () => {},
  } satisfies Follow & Terminal & { calls: string[] };
};

const beat = (box: string, at: number): [string, Push] => [
  `vitals:${box}`,
  { t: 'vitals', box, vitals: vitals(at) },
];

test('while a page is slow only the latest of each is kept, and the streams are held', () => {
  const { state, page, kinds } = make();
  const [follow, terminal] = [flow(), flow()];
  page.follow('b.1', page.turn('b.1'), follow);
  page.attach(page.nextTerm(), { session: 'b.1', terminal });
  state.buffered = FULL;
  page.data(1, new Uint8Array(1000));
  expect([follow.calls, terminal.calls]).toEqual([['pause'], ['pause']]);

  for (let at = 0; at < 10_000; at += 1) {
    page.push(...beat('a', at));
    page.push(...beat('b', at));
  }
  page.push('box:c', { t: 'box.gone', box: 'c' });
  page.drop('vitals:b');
  expect(kinds()).toEqual(['bytes']);
  page.drained(); // still nearly full
  expect(kinds()).toEqual(['bytes']);

  const late = flow();
  page.follow('b.2', page.turn('b.2'), late); // starts while the page is slow
  expect(late.calls).toEqual(['pause']);

  state.buffered = 0;
  page.drained();
  expect(kinds()).toEqual(['bytes', 'vitals', 'box.gone']);
  expect(JSON.parse(String(state.sent[1])).vitals.at).toBe(9_999);
  expect([follow, terminal, late].map(({ calls }) => calls.at(-1))).toEqual([
    'resume',
    'resume',
    'resume',
  ]);
  page.drained();
  expect(follow.calls).toEqual(['pause', 'resume']);
});

test('what fills it again on the way out keeps the rest', () => {
  const { state, page, kinds } = make();
  const follow = flow();
  page.follow('b.1', page.turn('b.1'), follow);
  state.buffered = FULL;
  page.stream({ t: 'session.gone', session: 'x' });
  for (const box of ['a', 'b', 'c']) page.push(...beat(box, 1));
  let looks = 0;
  Object.defineProperty(state, 'buffered', {
    get: () => {
      looks += 1;
      return looks === 1 ? 0 : FULL;
    },
  });
  page.drained();
  expect(kinds()).toEqual(['session.gone', 'vitals']);
  expect(follow.calls).toEqual(['pause', 'pause']);
});

test('a page that is gone takes nothing more, and lets go of what it had', () => {
  const { state, page } = make();
  const [follow, terminal, late] = [flow(), flow(), flow()];
  page.follow('b.1', page.turn('b.1'), follow);
  page.attach(page.nextTerm(), { session: 'b.1', terminal });
  const turn = page.turn('b.2');
  page.close(1001, 'over');
  expect(state.closed).toBe('1001 over');
  expect(page.gone).toBe(true);
  expect([follow.calls, terminal.calls]).toEqual([['close'], ['close']]);
  page.follow('b.2', turn, late);
  expect(late.calls).toEqual(['close']);
  page.push('k', { t: 'box.gone', box: 'x' });
  page.data(1, new Uint8Array(4));
  page.stream({ t: 'box.gone', box: 'x' });
  page.drained();
  page.end();
  expect(state.sent).toEqual([]);
});

test('large answers go one after the other, each once the page has read the last', async () => {
  const { state, page } = make();
  const asked: number[] = [];
  const large = (nth: number) =>
    page.large(async () => {
      asked.push(nth);
      state.buffered = FULL;
      page.answer({ re: nth, ok: true, out: null });
    });
  const all = [large(1), large(2), large(3)];
  await all[0];
  await Bun.sleep(5);
  expect(asked).toEqual([1]);
  state.buffered = 0;
  page.drained();
  await all[1];
  await Bun.sleep(5);
  expect(asked).toEqual([1, 2]);
  const last = caught(() => all[2]);
  page.end(); // it never read the second one
  expect((await last).code).toBe('bad_token');
  expect(asked).toEqual([1, 2]);
});

test('a session that is gone ends its streams and tells its terminals', () => {
  const { page, kinds } = make();
  const [follow, terminal, other] = [flow(), flow(), flow()];
  page.follow('b.1', page.turn('b.1'), follow);
  page.attach(page.nextTerm(), { session: 'b.1', terminal });
  page.attach(page.nextTerm(), { session: 'b.2', terminal: other });
  expect([page.sees('b.1'), page.sees('b.2'), page.sees('b.3')]).toEqual([true, true, false]);
  const late = page.turn('b.1');
  page.forget((session) => session === 'b.1');
  expect([follow.calls, terminal.calls, other.calls]).toEqual([['close'], ['close'], []]);
  expect(kinds()).toEqual(['term.end']);
  expect(page.sees('b.1')).toBe(false);
  // One that was on its way is let go, also when the session is opened once more meanwhile.
  const again = page.turn('b.1');
  page.follow('b.1', late, other);
  expect(other.calls).toEqual(['close']);
  expect(page.sees('b.1')).toBe(false);
  // And of what is over, or never was, nothing is kept: a page can stay open for months.
  page.giveUp('b.1', again);
  const { turns } = page as unknown as { readonly turns: ReadonlyMap<string, number> };
  expect(turns.size).toBe(0);
});
