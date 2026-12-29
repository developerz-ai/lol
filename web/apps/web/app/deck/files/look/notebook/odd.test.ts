// A notebook that somebody has bent: one wrong value at any place of it, and signs that nobody sees.
import { expect, test } from '@ultimat3/testing';
import { FULL, pageHere } from '../../../../../test/notebook-file';
import { asSeen } from '../../../parts/from-relay';
import { aStage } from '../testing/file';
import type { El } from '../testing/page';
import { notebook } from './notebook';

/** All that somebody could see, hear or copy of it. */
const saidIn = (el: El): readonly string[] =>
  [
    ...[el.title, el.alt, el.value, ...Object.values(el.attributes), ...Object.values(el.dataset)],
    ...el.children.flatMap((child) => (typeof child === 'string' ? [child] : saidIn(child))),
  ].filter((said): said is string => typeof said === 'string');
/** The same with each text in it, also a name, in other words, one after the other. */
function* reworded(value: unknown, as: (text: string) => string): Generator<unknown> {
  if (typeof value === 'string') yield as(value);
  if (typeof value !== 'object' || value === null) return;
  for (const [name, own] of Object.entries(value)) {
    for (const other of reworded(own, as)) {
      yield Array.isArray(value) ? value.with(Number(name), other) : { ...value, [name]: other };
    }
    if (!Array.isArray(value)) {
      const rest = Object.entries(value).filter(([key]) => key !== name);
      yield Object.fromEntries([...rest, [as(name), own]]);
    }
  }
}

test('nothing that is copied and not seen gets into the page, wherever it stands', async () => {
  const copied: string[] = [];
  const clipboard = { writeText: async (text: string) => void copied.push(text) };
  using now = pageHere({ navigator: { clipboard } });
  let shown = 0;
  const signs = ['\u001b', '\u202e', '\u0000', '\u200b'];
  /** All of them, each written as `as` says it. */
  const all = (as: (sign: string) => string): string => `${signs.map(as).join('')}[201~`;
  for (const written of [
    all((sign) => sign),
    all((sign) => `&#${sign.charCodeAt(0)};`),
    all((sign) => `&#x${sign.charCodeAt(0).toString(16)};`),
    all(encodeURIComponent),
    `\r${all((sign) => sign)}\r`,
  ]) {
    // In a table it stands in a cell, too.
    const as = (text: string) => `${written}${text.replace('<td>1', `<td>1${written}`)}${written}`;
    for (const book of reworded(FULL, as)) {
      const text = JSON.stringify(book);
      const at = aStage('/a/b.ipynb', { '/a/b.ipynb': text });
      const made = await notebook(at.stage, at.hooks).catch(() => undefined);
      if (made === undefined) continue;
      const page = at.el.children[0] as El;
      now.sight(page.all('img'), true);
      for (const button of page.all('button')) button.fire('click');
      for (const said of [at.told.facts, ...copied.splice(0), ...saidIn(page)]) {
        if (said !== asSeen(said)) expect.unreachable(`${JSON.stringify(said)} of ${text}`);
      }
      shown += 1;
      made.dispose();
    }
  }
  expect(shown).toBeGreaterThan(200);
});

const WRONG: readonly unknown[] = [
  ...[null, true, 0, -1, 1.5, 1e300, '', 'a', '__proto__', '%', '\ud800', '\r\u001b[', '$'],
  ...[[], {}, [[]], [null], [{}], ['a', 1], { a: 1 }, { length: 5 }, { 'image/png': {} }],
];
/** The same with another value at one place, for each place and each value. */
function* spoiled(value: unknown): Generator<unknown> {
  yield* WRONG;
  if (typeof value !== 'object' || value === null) return;
  for (const [name, own] of Object.entries(value)) {
    for (const other of spoiled(own)) {
      if (Array.isArray(value)) yield value.with(Number(name), other);
      else yield { ...value, [name]: other };
    }
    // And with it missing.
    if (Array.isArray(value)) yield value.toSpliced(Number(name), 1);
    else yield Object.fromEntries(Object.entries(value).filter(([key]) => key !== name));
  }
}

test(
  'one wrong value anywhere is never more than a notebook that is not shown',
  async () => {
    using now = pageHere();
    let shown = 0;
    let refused = 0;
    for (const book of spoiled(FULL)) {
      const text = JSON.stringify(book);
      const at = aStage('/a/b.ipynb', { '/a/b.ipynb': text });
      try {
        const { dispose } = await notebook(at.stage, at.hooks);
        now.sight((at.el.children[0] as El).all('img'), true);
        shown += 1;
        dispose();
      } catch (error) {
        const is = (error as { readonly code?: unknown }).code;
        if (is !== 'X_LOL_NOT_SHOWN') expect.unreachable(`${text.slice(0, 400)}: ${error}`);
        refused += 1;
      }
      expect(at.told.failures).toEqual([]);
    }
    // Nearly every one of them is a notebook still.
    expect([shown > 1_000, refused < 60]).toEqual([true, true]);
  },
  { timeoutMs: 60_000 },
);
