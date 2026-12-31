import { expect, mock, test } from 'bun:test';
import type { FoundLines } from '@web/protocol';

// The browser's Solid: under `bun test` its name answers the server's, where nothing reacts.
mock.module('solid-js', () => require('../../../../../../node_modules/solid-js/dist/solid.js'));
const { createRoot, createSignal, flush } = await import('solid-js');
const { createSearch, grouped, pieces, QUIET_MS } = await import('./search');
const { relayError } = await import('../../store/error');

const line = (
  name: string,
  n: number,
  text = '',
  at: readonly (readonly [number, number])[] = [],
) => ({
  ...{ name, line: n, text, at },
});

let count = 0;
const searchOf = (named?: string) => {
  count += 1;
  const box = named ?? `r/${count}`;
  const asked: { readonly text: string; readonly dir: string }[] = [];
  const answers: ((lines: FoundLines | Error) => void)[] = [];
  let due: { readonly run: () => void; readonly ms: number } | undefined;
  const [dir, setDir] = createSignal('/w', { ownedWrite: true });
  const made = createRoot((dispose) => ({
    dispose,
    search: createSearch({
      deck: {
        call: (async (_: string, __: string, input: { text: string; dir: string }) => {
          asked.push(input);
          const answer = await new Promise<FoundLines | Error>((go) => answers.push(go));
          if (answer instanceof Error) throw answer;
          return answer;
        }) as never,
      },
      box,
      dir,
      later: (run, ms) => {
        due = { run, ms };
        return () => {
          due = undefined;
        };
      },
    }),
  }));
  const settled = async (): Promise<void> => {
    await Bun.sleep(0);
    flush();
  };
  return {
    ...made,
    asked,
    setDir,
    texts: () => asked.map(({ text }) => text),
    waits: () => due?.ms,
    /** So long has nobody typed. */
    pause: async (): Promise<void> => {
      const now = due;
      due = undefined;
      now?.run();
      await settled();
    },
    answer: async (with_: FoundLines | Error): Promise<void> => {
      answers.shift()?.(with_);
      await settled();
    },
    names: () => made.search.found()?.lines.map(({ name }) => name),
  };
};
const found = (...names: readonly string[]): FoundLines => ({
  ...{ lines: names.map((name) => line(name, 1)), more: false },
});

test('it is asked for once somebody stops typing, and a switch at once', async () => {
  const it = searchOf();
  it.search.set({ text: 'a' });
  it.search.set({ text: 'ab' });
  expect([it.waits(), it.asked]).toEqual([QUIET_MS, []]);
  await it.pause();
  expect(it.asked).toEqual([
    {
      box: expect.any(String),
      dir: '/w',
      text: 'ab',
      isCase: false,
      isWord: false,
      isPattern: false,
    },
  ] as never);
  expect(it.search.isBusy()).toBe(true);
  await it.answer(found('1'));
  expect([it.names(), it.search.isBusy()]).toEqual([['1'], false]);
  it.search.set({ isCase: true });
  expect(it.waits()).toBe(0);
  await it.pause();
  expect(it.asked.at(-1)).toMatchObject({ text: 'ab', isCase: true });
});

test('never two at once: what was typed meanwhile is asked for then, and an old answer replaces nothing', async () => {
  const it = searchOf();
  it.search.set({ text: 'a' });
  await it.pause();
  await it.answer(found('of a'));
  it.search.set({ text: 'ab' });
  await it.pause();
  it.search.set({ text: 'abc' });
  await it.pause();
  it.search.set({ text: 'abcd' });
  await it.pause();
  expect(it.texts()).toEqual(['a', 'ab']);
  await it.answer(found('of ab'));
  expect([it.texts(), it.names()]).toEqual([['a', 'ab', 'abcd'], ['of a']]);
  await it.answer(found('of abcd'));
  expect(it.names()).toEqual(['of abcd']);
});

test('lines are of what is looked for now only once they have come for it', async () => {
  const it = searchOf();
  const isFresh = () => it.search.isFresh();
  expect(isFresh()).toBe(false);
  it.search.set({ text: 'a' });
  await it.pause();
  await it.answer(found('of a'));
  expect(isFresh()).toBe(true);
  it.search.set({ text: 'ab' });
  // At once, and not only when it is drawn: the next key may be Enter.
  expect([isFresh(), it.names()]).toEqual([false, ['of a']]);
  await it.pause();
  expect(isFresh()).toBe(false);
  await it.answer(found('of ab'));
  expect(isFresh()).toBe(true);
  // The same words in another folder are something else.
  it.setDir('/w/src');
  flush();
  expect(isFresh()).toBe(false);
});

test('an empty field has no lines, and what comes for it later is dropped', async () => {
  const it = searchOf();
  it.search.again();
  expect(it.waits()).toBeUndefined();
  it.search.set({ text: 'a' });
  await it.pause();
  it.search.set({ text: ' ' });
  await it.answer(found('of a'));
  expect([it.names(), it.waits(), it.texts()]).toEqual([undefined, undefined, ['a']]);
});

test('a refusal takes the place of the lines, and the next answer that of the refusal', async () => {
  const it = searchOf();
  it.search.set({ text: '(', isPattern: true });
  await it.pause();
  await it.answer(relayError({ code: 'invalid', message: 'no pattern' }));
  expect([it.search.why()?.message, it.names()]).toEqual(['no pattern', undefined]);
  it.search.set({ text: '()' });
  await it.pause();
  await it.answer(found('1'));
  expect([it.search.why(), it.names()]).toEqual([undefined, ['1']]);
});

test('another folder on top is another search, and the words are there when the window comes back', async () => {
  const it = searchOf('r/same');
  it.search.set({ text: 'a' });
  await it.pause();
  it.setDir('/w/in');
  flush();
  it.search.again();
  await it.pause();
  await it.answer(found('of w'));
  expect([it.names(), it.asked.map(({ dir }) => dir)]).toEqual([undefined, ['/w', '/w/in']]);
  await it.answer(found('of in'));
  expect(it.search.found()?.dir).toBe('/w/in');
  it.search.again();
  await it.pause();
  it.dispose();
  await it.answer(found('late'));
  expect(it.names()).toEqual(['of in']);
  const next = searchOf('r/same');
  expect(next.search.sought().text).toBe('a');
  next.search.again();
  await next.pause();
  expect(next.texts()).toEqual(['a']);
});

test('the lines of one file stand together, and what was found in them is told apart', () => {
  const lines = [line('a', 1), line('a', 4), line('b', 2), line('a', 9)];
  expect(grouped(lines).map(({ name, from, lines: own }) => [name, from, own.length])).toEqual([
    ['a', 0, 2],
    ['b', 2, 1],
    ['a', 3, 1],
  ]);
  const cut = (text: string, ...at: readonly (readonly [number, number])[]) =>
    pieces(line('a', 1, text, at))
      .map(([piece, isFound]) => (isFound ? `<${piece}>` : piece))
      .join('|');
  expect(cut('  let a = a;', [6, 7], [10, 11])).toBe('let |<a>| = |<a>|;');
  expect(cut('\tnone')).toBe('none');
  // Blanks that were looked for are there, and a place that lies in another one is left out.
  expect(cut('  a', [0, 2])).toBe('<  >|a');
  expect(cut('abc', [0, 2], [1, 3])).toBe('<ab>|c');
  // Its beginning in sight and its end not is not enough.
  expect(cut(`${'x'.repeat(20)}somewhere`, [20, 29])).toBe(`…|${'x'.repeat(12)}|<somewhere>`);
  // One that is longer than the row is seen from its beginning.
  expect(cut(`  ${'y'.repeat(40)}`, [2, 42])).toBe(`<${'y'.repeat(40)}>`);
  // Far to the right it would be out of sight.
  expect(cut(`  ${'x'.repeat(40)}here`, [42, 46])).toBe(`…|${'x'.repeat(12)}|<here>`);
});
