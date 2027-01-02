// A text of which only a part is here: which one that is, how one gets to another, and what of a file
// that is all here it does not have.
import { afterAll, beforeAll } from 'bun:test';
import { mkdtemp, rm } from 'node:fs/promises';
import { tmpdir } from 'node:os';
import { join } from 'node:path';
import { expect, test } from '@ultimat3/testing';
import { browserOfFile, openFile, PATH } from '../../../../test/open-file';
import { type Driver, describeStage } from '../../../../test/stage';
import type { RestProps } from '../look/contract';

const LINES = 40_000;
/** 20 letters each with its end, so a part has some 13,000 of them. */
const lineOf = (n: number): string => `line ${String(n).padStart(14, '0')}`;
const LARGE = `${Array.from({ length: LINES }, (_, at) => lineOf(at + 1)).join('\n')}\n`;

/** The script of the viewers, in a folder of its own: it hands on what it is given. */
let folder = '';
let isUp = true;
let rest: RestProps | undefined;
beforeAll(async () => {
  folder = await mkdtemp(join(tmpdir(), 'lol-rest-'));
  await Bun.write(
    join(folder, 'look.js'),
    'export const rest = (_, props) => globalThis.lolRest(props);',
  );
});
afterAll(() => rm(folder, { recursive: true }));

const parts = (it: Driver): void => {
  const file = openFile(it);
  const { ask, code, edit, field, kinds, open, state, tell, view, ways } = file;
  /** What is said of it, which stands over the text. */
  const shown = (): string => it.text('dialog [data-file]').slice(0, 400);
  const first = (): string => code().split('\n')[0] ?? '';
  const last = (): string => code().trimEnd().split('\n').at(-1) ?? '';
  const numbers = (): readonly string[] =>
    it
      .page()
      .all('dialog pre [data-n]')
      .flatMap((each) => each.getAttribute('data-n')?.split('\n') ?? []);
  /** The line that is marked, by its number. */
  const marked = (): string | undefined => {
    const [part] = it.page().all('dialog pre [data-marked]');
    const at = Number(part?.style.getPropertyValue('--at'));
    return part?.getAttribute('data-n')?.split('\n')[at];
  };
  const go = async (line: number): Promise<void> => {
    it.page().fire('dialog input', 'focus');
    await it.settle();
    await it.type('dialog input', `a.ts:${line}`);
    await it.until(() => it.page().find('dialog [role="option"]') !== null);
    await it.key('dialog input', 'Enter');
  };
  /** As a browser has it: nothing scrolls past its end. */
  const scrolls = (): void => {
    const element = view() as unknown as { scrollTop: number; scrollHeight: number };
    let top = element.scrollTop;
    Object.defineProperties(element, {
      scrollHeight: { configurable: true, get: () => numbers().length * 20 },
      clientHeight: { configurable: true, value: 600 },
      scrollTop: {
        configurable: true,
        get: () => top,
        set: (to: number) => {
          top = Math.max(0, Math.min(to, numbers().length * 20 - 600));
        },
      },
    });
  };
  /** The number of the line on top. */
  const top = (): number => Number(numbers()[Math.round((view()?.scrollTop ?? 0) / 20)]);

  // Before the others: a script that came is kept for good.
  test('without the script of the viewers it is readable, and that it lacks is said', async () => {
    isUp = false;
    file.now = LARGE;
    await open();
    await it.until(() => shown().includes('did not load'));
    expect([first(), rest]).toEqual([lineOf(1), undefined]);
    isUp = true;
  });

  test('it opens with its first part, and says how much that is', async () => {
    file.now = LARGE;
    await open();
    await it.until(() => first() === lineOf(1));
    expect(shown()).toContain('Only the first 256kB of 781kB are here');
    expect([numbers()[0], numbers().length]).toEqual(['1', code().split('\n').length]);
    // Nothing of it can be changed here, and it is not opened to be.
    expect(it.button('Edit')).toBeUndefined();
    await it.key('dialog [data-file]', 'e');
    expect(field()).toBeNull();
    // That its lines end in two ways is another reason for that.
    expect(shown()).not.toContain('two ways');
  });

  test('its end is one press away, with the numbers its lines have, and so is its start', async () => {
    file.now = LARGE;
    await open();
    await it.until(() => first() === lineOf(1));
    scrolls();
    await it.press('Go to the end');
    await it.until(() => last() === lineOf(LINES));
    expect(shown()).toContain('Only the last 256kB of 781kB are here');
    expect([numbers()[0], numbers().at(-1)]).toEqual([
      ...[String(Number(first().slice(5))), String(LINES + 1)],
    ]);
    expect(top()).toBe(LINES + 2 - 30);
    // What was written since comes with the next press.
    file.now = `${LARGE}${lineOf(LINES + 1)}\n`;
    await it.press('Go to the end');
    await it.until(() => last() === lineOf(LINES + 1));
    expect(top()).toBe(LINES + 3 - 30);
    await it.press('Go to the start');
    await it.until(() => first() === lineOf(1));
    expect(top()).toBe(1);
    // By the keys every editor has for it.
    expect(await it.key('dialog [data-file]', 'End', { ctrlKey: true })).toBe(true);
    await it.until(() => last() === lineOf(LINES + 1));
    expect(await it.key('dialog [data-file]', 'Home', { ctrlKey: true })).toBe(true);
    await it.until(() => first() === lineOf(1));
  });

  test('a line that is asked for is there and marked, with what is around it', async () => {
    file.now = LARGE;
    await open({ line: 20_000 });
    await it.until(() => marked() === '20000');
    expect(shown()).toContain('Only 256kB of 781kB are here');
    scrolls();
    const reads = ask('files.read');
    expect(code().split('\n')[20_000 - Number(numbers()[0])]).toBe(lineOf(20_000));
    // Another one of this part is there without a word to the server.
    await go(20_500);
    await it.until(() => marked() === '20500');
    expect([top(), ask('files.read')]).toEqual([20_490, reads]);
    // One that is not in it brings another part.
    await go(39_000);
    await it.until(() => marked() === '39000');
    expect([top(), ask('files.read')]).toEqual([38_990, reads + 1]);
    // Past the end it is the last one.
    await go(99_999);
    await it.until(() => marked() === String(LINES + 1));
    // And who goes elsewhere from there is not brought back to it.
    await it.press('Go to the start');
    await it.until(() => first() === lineOf(1));
    await it.settle();
    expect([first(), marked(), top()]).toEqual([lineOf(1), undefined, 1]);
  });

  test('two parts that read the same are told apart: its lines have their own numbers', async () => {
    // Sixteen bytes each, so every part from the middle of it has the same text.
    file.now = `${'x'.repeat(15)}\n`.repeat(60_000);
    await open({ line: 20_000 });
    await it.until(() => marked() === '20000');
    const was = code();
    await go(40_000);
    await it.until(() => marked() === '40000');
    expect([code() === was, numbers().includes('20000')]).toEqual([true, false]);
  });

  test('written on all the time it is read once at a time, and from what is known of it', async () => {
    file.change = state('new');
    file.now = LARGE;
    await open();
    await it.until(() => first() === lineOf(1));
    await it.press('Go to the end');
    await it.until(() => last() === lineOf(LINES));
    const from = (Number(numbers()[0]) - 1) * 20;
    const reads = ask('files.read');
    const { promise, resolve } = Promise.withResolvers<void>();
    file.late = promise;
    for (const by of [1, 2, 3]) {
      await tell(state('new', { at: 1 + by }), `${file.now}${lineOf(LINES + by)}\n`);
    }
    expect(ask('files.read')).toBe(reads + 1);
    expect(it.asked('files.read').at(-1)).toMatchObject({
      near: 'end',
      seen: { line: from / 20 + 1, from, to: LARGE.length, stamp: `of ${LARGE.slice(from)}` },
    });
    // It took this long, and is left alone for ten times that.
    await Bun.sleep(40);
    const began = performance.now();
    file.late = undefined;
    resolve();
    await it.until(() => ask('files.read') > reads + 1);
    expect(performance.now() - began).toBeGreaterThan(400);
    // What came meanwhile comes then, in one go.
    await it.until(() => last() === lineOf(LINES + 3));
    await it.settle();
    expect(ask('files.read')).toBe(reads + 2);
  });

  test('left and opened again it is where somebody was, in the part with that line', async () => {
    file.now = LARGE;
    await open();
    await it.until(() => first() === lineOf(1));
    await it.press('Go to the end');
    await it.until(() => last() === lineOf(LINES));
    scrolls();
    Object.assign(view() ?? {}, { scrollTop: 100 * 20 });
    const line = top();
    it.page().fire('dialog section section', 'scroll');
    it.stage().nav.close();
    await it.settle();
    const box = it.stage().deck.session('home/9')?.box ?? '';
    it.stage().nav.open({ name: 'files', box, of: 'home/9', dir: PATH.slice(0, -9) });
    await it.until(() => code() !== '');
    await it.settle();
    expect(it.asked('files.read').at(-1)).toMatchObject({ near: line });
    expect(top()).toBe(line);
  });

  test('written on while somebody reads it stays where they are, and its end stays its end', async () => {
    file.change = state('new');
    file.now = LARGE;
    await open({ line: 39_000 });
    await it.until(() => marked() === '39000');
    scrolls();
    await go(38_500);
    await it.until(() => marked() === '38500');
    const grown = (by: number): string =>
      `${LARGE}${Array.from({ length: by }, (_, at) => `${lineOf(LINES + 1 + at)}\n`).join('')}`;
    await tell(state('new', { at: 2 }), grown(300));
    await it.until(() => shown().includes('787kB'));
    expect([top(), marked()]).toEqual([38_490, '38500']);
    await it.press('Go to the end');
    await it.until(() => last() === lineOf(LINES + 300));
    await tell(state('new', { at: 3 }), grown(310));
    await it.until(() => last() === lineOf(LINES + 310));
    expect(top()).toBe(LINES + 310 + 2 - 30);
    // Scrolled up from there one reads on, whatever comes below.
    Object.assign(view() ?? {}, { scrollTop: (view()?.scrollTop ?? 0) - 2000 });
    const line = top();
    await tell(state('new', { at: 4 }), grown(320));
    await it.until(() => last() === lineOf(LINES + 320));
    expect(top()).toBe(line);
  });

  test('the viewers put a download of all of it into its head', async () => {
    file.now = LARGE;
    await open();
    await it.until(() => rest !== undefined && first() === lineOf(1));
    it.stage().answer('files.bytes', ({ path, at, length }) => {
      expect(path).toBe(PATH);
      return { bytes: btoa(LARGE.slice(at, at + length)), size: LARGE.length, stamp: '1-1' };
    });
    expect(rest?.path).toBe(PATH);
    expect(await rest?.read(PATH, { at: 20, length: 20 })).toMatchObject({
      bytes: btoa(`${lineOf(2)}\n`),
    });
    it.stage().answer('files.bytes', () => {
      throw it.stage().refuse({ code: 'not_found', message: 'It is gone.' });
    });
    expect(await rest?.read(PATH, { at: 0, length: 20 })).toMatchObject({
      why: { code: 'not_found', message: 'It is gone.' },
    });
    // What they say of one that failed stands over the text, which stays.
    rest?.fail({ code: 'tooBig', message: 'It is too large to be downloaded here.' });
    await it.until(() => shown().includes('too large to be downloaded'));
    expect(first()).toBe(lineOf(1));
  });

  test('it is compared with nothing, also where the last commit has a small one', async () => {
    file.change = state('changed');
    file.now = LARGE;
    await open({ isChange: true });
    await it.until(() => first() === lineOf(1));
    await it.settle();
    expect([kinds(), ways()]).toEqual([[], []]);
    expect(shown()).toContain('too large to edit or compare');
  });

  test('one that gets as large while somebody types in it takes nothing from them', async () => {
    file.change = state('changed');
    await edit();
    await it.type('dialog textarea', 'mine\n');
    await tell(state('changed', { at: 2 }), LARGE);
    await it.settle();
    expect([field()?.value, shown().includes('Not saved')]).toEqual(['mine\n', true]);
    await it.key('dialog [data-file]', 's', { ctrlKey: true });
    await it.until(() => shown().includes('has changed meanwhile'));
    // A part of it says nothing of how the two differ.
    await it.press('Show the difference');
    await it.until(() => shown().includes('files of up to 256 KB'));
    expect([field()?.value, file.now]).toEqual(['mine\n', LARGE]);
  });
};

describeStage('shells', parts, {
  globals: {
    ...browserOfFile,
    lolRest: (props: RestProps) => {
      rest = props;
      return () => {
        rest = undefined;
      };
    },
    fetch: async (address: string) => {
      if (!isUp) throw new TypeError('Failed to fetch');
      expect(address).toBe('/deck/files/look');
      return new Response(`<div data-x-entry="/islands/..${folder}/look.js"></div>`);
    },
  },
});
