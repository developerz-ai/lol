// The view of the changes as somebody uses it: with the keys, with a hand, and while the text
// changes under it. The page has no layout, so this one gives it one: each row is 20 high.
import { afterEach, expect, test } from 'bun:test';
import { join } from 'node:path';
import { buildIslands } from '@ultimat3/cli';
import { type MountedIsland, mountIslandState } from '@ultimat3/testing';
import { furnish } from '../../../../test/stage';
import type { DiffHook } from './diff.island';
import { diffStates } from './diff.island.states';
import { BASKET } from './sample';

const root = join(import.meta.dir, '../../../../../..');
/** The first test builds the island, and on a busy machine that takes its time. */
const BUILD_MS = 240_000;

type Element = NonNullable<ReturnType<MountedIsland['find']>>;
type Hook = NonNullable<DiffHook['lolDiff']>;
type Held = Parameters<Hook['begin']>[0];

const ROW = 20;
const HEIGHT = 300;

const isOf = (element: Element, name: string): boolean =>
  element.nodeType === 1 &&
  element.className.split(' ').some((each) => each.startsWith(`${name}_`));

/** Without the marks that Solid leaves between them. */
const kids = (element: Element): readonly Element[] =>
  (element.children as unknown as readonly Element[]).filter((each) => each.nodeType === 1);

const sizeOf = (element: Element): number => {
  if (element.nodeType !== 1 || isOf(element, 'head')) return 0;
  if (element.hasAttribute('data-n') || isOf(element, 'fold')) return ROW;
  if (isOf(element, 'plain')) return element.textContent.split('\n').length * ROW;
  const sizes = (element.children as unknown as readonly Element[]).map(sizeOf);
  return isOf(element, 'pair') ? Math.max(...sizes) : sizes.reduce((sum, size) => sum + size, 0);
};

const topOf = (element: Element): number => {
  let top = 0;
  for (let node = element; !isOf(node, 'scroller'); node = node.parentNode as unknown as Element) {
    if (node.parentNode === null) return 0;
    const beside = node.parentNode.children as unknown as readonly Element[];
    top += beside.slice(0, beside.indexOf(node)).reduce((sum, each) => sum + sizeOf(each), 0);
    top -= isOf(node.parentNode as unknown as Element, 'scroller')
      ? (node.parentNode as unknown as Element).scrollTop
      : 0;
  }
  return top;
};

interface Seen {
  readonly root: unknown;
  readonly targets: Set<Element>;
  readonly come: (all: readonly Element[]) => void;
}

const open = async (
  state: string,
  more: {
    readonly width?: number;
    readonly kept?: Map<string, string>;
    /** The parts of the page that are near are told one by one. */
    readonly isWatched?: boolean;
    readonly globals?: Readonly<Record<string, unknown>>;
  } = {},
) => {
  const kept = more.kept ?? new Map<string, string>();
  let held: Held | undefined;
  const watches: Seen[] = [];
  class Watch {
    readonly #targets = new Set<Element>();
    constructor(run: (all: readonly unknown[]) => void, given: { readonly root: unknown }) {
      watches.push({
        root: given.root,
        targets: this.#targets,
        come: (all) => run(all.map((target) => ({ target, isIntersecting: true }))),
      });
    }
    observe(target: Element): void {
      this.#targets.add(target);
    }
    unobserve(target: Element): void {
      this.#targets.delete(target);
    }
    disconnect(): void {
      this.#targets.clear();
    }
  }
  const lolDiff: Hook = {
    begin: (given) => {
      held = given;
      furnish();
      Object.assign(globalThis.Element.prototype, {
        getBoundingClientRect(this: Element) {
          const top = topOf(this);
          return { top, bottom: top + sizeOf(this) };
        },
      });
    },
    view: (element) => {
      let top = 0;
      Object.defineProperties(element, {
        clientWidth: { value: more.width ?? 700, writable: true },
        clientHeight: { value: HEIGHT, writable: true },
        scrollHeight: { get: () => sizeOf(element as unknown as Element) },
        // Never above its top; how far down it goes no test has to know.
        scrollTop: {
          get: () => top,
          set: (to: number) => {
            top = Math.max(0, to);
          },
        },
      });
    },
  };
  const page = await mountIslandState(diffStates, state, {
    build: buildIslands,
    root,
    globals: {
      lolDiff,
      HTMLElement: Object,
      getComputedStyle: () => ({ fontSize: '16px' }),
      localStorage: {
        getItem: (key: string) => kept.get(key) ?? null,
        setItem: (key: string, value: string) => void kept.set(key, value),
      },
      ...(more.isWatched === true ? { IntersectionObserver: Watch } : {}),
      ...more.globals,
    },
  });
  page.flush();
  const { to, asked } = held as unknown as Held;
  const view = (): Element => page.find('section[aria-label="Changes in basket.ts"]') as Element;
  const lines = (): readonly Element[] => page.all('[data-n]');
  const button = (words: string, at = 0): Element => {
    const all = page
      .all('button')
      .filter((each) => (each.getAttribute('aria-label') ?? each.textContent).startsWith(words));
    return all[at] ?? expect.unreachable(`nothing says "${words}"`);
  };
  return {
    page,
    asked,
    view,
    lines,
    button,
    kept,
    watches,
    [Symbol.dispose]: () => page[Symbol.dispose](),
    to: (texts: Parameters<Held['to']>[0]) => {
      to(texts);
      page.flush();
    },
    press: (words: string, at = 0) => page.fire(button(words, at), 'click'),
    /** As it is read: the sign, the numbers and the words. */
    read: () =>
      lines().map((each) => {
        const sign = isOf((each.children as unknown as Element[])[0] as Element, 'sign');
        const words = each.textContent.replace(/\n$/, '').slice(sign ? 1 : 0);
        return `${sign ? each.textContent[0] : ' '} ${each.getAttribute('data-n')} ${words}`;
      }),
    status: () => page.text('[role="status"]'),
    /** The line that is so far down in what is in sight. */
    lineAt: (down: number) =>
      lines()
        .find((each) => topOf(each) === down)
        ?.textContent.trim(),
    current: () => page.find('[aria-current="true"]')?.getAttribute('aria-label') ?? undefined,
    key: (name: string, held_: Readonly<Record<string, unknown>> = {}) => {
      let isTaken = false;
      const outer = view().parentNode as unknown as Element;
      const preventDefault = (): void => {
        isTaken = true;
      };
      outer.listenerFor('keydown')?.({ key: name, ...held_, preventDefault });
      page.flush();
      return isTaken;
    },
    hasKeys: () => document.activeElement === (view() as unknown),
  };
};

let it: Awaited<ReturnType<typeof open>>;
afterEach(() => it[Symbol.dispose]());

test(
  'the lines of both texts with their signs and numbers, and the word that is another',
  async () => {
    it = await open('default');
    const rows = it.read();
    expect(rows.slice(0, 5)).toEqual([
      "  15  15   item11: price(11, 'EUR'),",
      "  16  16   item12: price(12, 'EUR'),",
      "  17  17   item13: price(13, 'EUR'),",
      "− 18       item14: price(14, 'EUR'),",
      "+     18   item14: price(14, 'USD'),",
    ]);
    expect(
      it.page
        .all('span')
        .filter((each) => isOf(each, 'other'))
        .map((each) => each.textContent),
    )
      // `19` became `0.19`, and the last line another one.
      .toEqual(['EUR', 'USD', 'slice', 'toSpliced', '0, ', '19', '0.19']);
    // In the colours of the language, on both sides.
    const [gone, fresh] = it.lines().slice(3, 5) as [Element, Element];
    for (const line of [gone, fresh]) {
      const words = (line.children as unknown as Element[])[1]?.children as unknown as Element[];
      expect(words.some((each) => each.nodeType === 1 && isOf(each, 'call'))).toBe(true);
    }
    // No line of an added function is another version of one.
    expect(rows.filter((row) => row.startsWith('+'))).toContain(
      '+     40 export function first(all: readonly Price[]): Price | undefined {',
    );
    expect(it.lines().some((each) => each.textContent.trim() === '')).toBe(true);
  },
  BUILD_MS,
);

test('it begins at the first change, a third down, and the keys go on from there', async () => {
  it = await open('default');
  expect([it.status(), it.current()]).toEqual(['1 of 4', 'Change 1 of 4']);
  // Above it there is less than a third: it is as far down as it can be.
  expect([it.view().scrollTop, it.lineAt(80)?.slice(0, 8)]).toEqual([0, '−  item1']);
  expect(it.key('F7')).toBe(true);
  expect(it.status()).toBe('2 of 4');
  expect(it.lineAt(100)).toContain('export function first');
  it.key('F7');
  expect(it.lineAt(100)).toContain('eslint-disable-next-line');
  it.key('F7', { shiftKey: true });
  expect([it.status(), it.lineAt(100)?.slice(0, 7)]).toEqual(['2 of 4', '+export']);
  it.press('Next change');
  it.press('Next change');
  expect([it.status(), it.asked]).toEqual(['4 of 4', []]);
  it.press('Next change');
  expect([it.status(), it.asked]).toEqual(['4 of 4', [['end', 1]]]);
  for (let n = 0; n < 4; n++) it.press('Previous change');
  expect([it.status(), it.asked.at(-1)]).toEqual(['1 of 4', ['end', -1]]);
  // Another key is somebody else's.
  expect([it.key('F6'), it.key('F7', { ctrlKey: true })]).toEqual([false, false]);
  // What is around it hands the key over.
  it.page.fire(it.view(), 'lol-step', { detail: 1 });
  expect(it.status()).toBe('2 of 4');
});

test('somebody who scrolls is at the change they see', async () => {
  it = await open('default');
  it.press('14 unchanged lines');
  it.page.scroll(it.view(), { top: 0 });
  expect([it.status(), it.current()]).toEqual(['4 changes', undefined]);
  it.key('F7');
  expect(it.status()).toBe('1 of 4');
  const { scrollTop } = it.view();
  // The browser says so after each step too: that was no hand.
  it.page.scroll(it.view(), { top: scrollTop });
  expect(it.status()).toBe('1 of 4');
  it.page.scroll(it.view(), { top: scrollTop + 10_000 });
  expect(it.status()).toBe('4 of 4');
  it.key('F7', { shiftKey: true });
  expect(it.status()).toBe('3 of 4');
});

test('at the very end one is at the last change, however far down it is seen', async () => {
  it = await open('default');
  it.key('F7');
  // The last change is in sight then, and below where the keys put one.
  it.page.scroll(it.view(), { top: it.view().scrollHeight - HEIGHT });
  expect(it.status()).toBe('4 of 4');
  it.key('F7');
  expect(it.asked.at(-1)).toEqual(['end', 1]);
});

test('a change is rolled back alone, and the next one is the one after it', async () => {
  it = await open('default');
  it.key('F7');
  it.press('Roll back', 1);
  const [what, text] = it.asked[0] ?? [];
  expect(what).toBe('text');
  expect(text).not.toContain('function first');
  expect(text).toContain("'USD'");
  expect(text).toContain('0.19');
  expect(it.hasKeys()).toBe(true);
  // It was the second one, and one is between the first and what was the third.
  expect(it.status()).toBe('3 changes');
  it.key('F7');
  expect([it.status(), it.lineAt(100)]).toEqual(['2 of 3', '−  // eslint-disable-next-line']);
  it.press('Roll back', 1);
  it.key('F7', { shiftKey: true });
  expect(it.status()).toBe('1 of 2');
  it.press('Roll back');
  it.press('Roll back');
  expect(it.asked.at(-1)).toEqual(['text', BASKET.was]);
  expect(it.page.text('p')).toBe('No differences');
  expect(it.status()).toBe('');
  // The keys go on to the next file.
  it.key('F7');
  expect(it.asked.at(-1)).toEqual(['end', 1]);
});

test('from a change one goes to its line in the text', async () => {
  it = await open('default');
  it.press('Go to line', 1);
  it.press('Go to line', 2);
  expect(it.asked).toEqual([
    ['line', 40],
    ['line', 45],
  ]);
  it.to({ was: 'a\nb\n', now: 'a\n' });
  // The last line is gone: the one before it is where it was.
  expect(it.button('Go to line').textContent).toBe('Go to line 1');
});

test('a fold opens at a press and stays open while the text changes', async () => {
  it = await open('default');
  const folds = (): readonly string[] =>
    it.page
      .all('button')
      .filter((each) => isOf(each, 'fold'))
      .map((each) => each.textContent);
  expect(folds()).toEqual(['14 unchanged lines', '15 unchanged lines']);
  const before = it.lines().length;
  it.press('14 unchanged lines');
  expect([folds(), it.lines().length, it.hasKeys()]).toEqual([
    ['15 unchanged lines'],
    before + 14,
    true,
  ]);
  it.to({ now: BASKET.now.replace("item5: price(5, 'EUR')", "item5: price(5, 'CHF')") });
  expect(folds()).toEqual(['15 unchanged lines']);
  expect(it.read()[0]).toBe("   1   1 import { price } from './price';");
  // Of another text before they are other lines.
  it.to({ was: `${BASKET.was}// more\n`, now: BASKET.now });
  expect(folds()).toEqual(['14 unchanged lines', '15 unchanged lines']);
});

test('a row is the same element while lines come above it, and what is on top stays there', async () => {
  it = await open('default');
  it.press('14 unchanged lines');
  it.key('F7');
  it.key('F7');
  const [top, before] = [it.lineAt(0), it.lines()];
  expect(top).toBeDefined();
  const numbers = before.map((each) => each.getAttribute('data-n'));
  const words = before.map((each) => (each.children as unknown as Element[]).at(-1)?.children[0]);
  const { scrollTop } = it.view();
  it.to({ now: `// one\n// two\n${BASKET.now}` });
  const after = it.lines();
  expect(before.every((each) => after.includes(each))).toBe(true);
  expect(after).toHaveLength(before.length + 2);
  expect(before.map((each) => (each.children as unknown as Element[]).at(-1)?.children[0])).toEqual(
    words,
  );
  // Only its number has moved on, and the page with it.
  expect(before.map((each) => each.getAttribute('data-n'))).not.toEqual(numbers);
  expect([it.lineAt(0), it.view().scrollTop]).toEqual([top, scrollTop + 40]);
  expect(it.status()).toBe('4 of 5');
  // It was no hand that has scrolled there.
  it.page.scroll(it.view(), { top: it.view().scrollTop });
  expect(it.status()).toBe('4 of 5');
});

test('a browser that holds the lines in place by itself is left to it', async () => {
  it = await open('default', { globals: { CSS: { supports: () => true } } });
  it.key('F7');
  const { scrollTop } = it.view();
  it.to({ now: `// one\n${BASKET.now}` });
  expect(it.view().scrollTop).toBe(scrollTop);
});

test('side by side, where there is room and somebody wants it', async () => {
  const kept = new Map<string, string>();
  it = await open('default', { width: 1000, kept });
  const pairs = (): readonly Element[] => it.page.all('div').filter((each) => isOf(each, 'pair'));
  expect(pairs()).toEqual([]);
  it.key('F7');
  it.press('Side by side');
  expect(it.button('Side by side').getAttribute('aria-pressed')).toBe('true');
  // The change somebody was at is where it was.
  expect([it.status(), it.lineAt(100)]).toEqual(['2 of 4', '']);
  const sides = pairs().map((each) =>
    kids(each).map((line) => [
      line.getAttribute('data-is'),
      line.getAttribute('data-n'),
      line.textContent.trim(),
    ]),
  );
  expect(sides).toContainEqual([
    ['gone', '18', "−  item14: price(14, 'EUR'),"],
    ['new', '18', "+  item14: price(14, 'USD'),"],
  ]);
  expect(sides).toContainEqual([
    ['none', '  ', ''],
    ['new', '41', '+  return all[0];'],
  ]);
  // A pull over both columns marks the one it began in.
  const [cell] = it.page.all('[data-side="now"]') as [Element];
  it.page.fire(it.view(), 'pointerdown', { target: cell });
  expect(it.view().getAttribute('data-marking')).toBe('now');
  // Too narrow, and it is one column again; the wish is kept.
  it.page.resize(it.view(), { width: 600 });
  expect([pairs().length, it.page.find('[aria-pressed]')]).toEqual([0, null]);
  it.page.fire(it.view(), 'pointerdown', { target: it.lines()[0] });
  expect(it.view().getAttribute('data-marking')).toBeNull();
  it[Symbol.dispose]();
  it = await open('default', { width: 1000, kept });
  expect(pairs().length).toBeGreaterThan(10);
});

test('a new file is one column of new lines, and there is nothing to go back to', async () => {
  it = await open('new', { width: 1000, kept: new Map([['lol.diff.sides', 'yes']]) });
  expect(it.lines().every((each) => each.getAttribute('data-is') === 'new')).toBe(true);
  expect(it.read()[0]).toBe("+  1 import { price } from './price';");
  expect([it.status(), it.current()]).toEqual(['1 of 1', undefined]);
  const buttons = it.page.all('button').map((each) => each.getAttribute('aria-label'));
  expect(buttons.some((label) => label?.startsWith('Side'))).toBe(false);
  expect(it.page.all('button').some((each) => each.textContent === 'Roll back')).toBe(false);
});

test('what was written into an empty file can be rolled back, a file is left then', async () => {
  it = await open('default');
  it.to({ was: '', now: 'a\n' });
  it.press('Roll back');
  expect(it.asked).toEqual([['text', '']]);
});

test('a file that is gone is one column of lines that can come back', async () => {
  it = await open('gone', { width: 1000 });
  expect(it.lines().every((each) => each.getAttribute('data-is') === 'gone')).toBe(true);
  it.press('Roll back');
  expect(it.asked).toEqual([['text', BASKET.was]]);
});

test('a last line that only lost its end says so', async () => {
  it = await open('same');
  expect(it.page.text('p')).toBe('No differences');
  it.to({ was: 'a\nb\n', now: 'a\nb' });
  expect(it.read()).toEqual(['  1  1 a', '− 2    b', '+    2 bno newline at the end']);
  // The first change there is, is where it begins.
  expect(it.status()).toBe('1 of 1');
});

test('of a large file only what is near is drawn, the rest is there as text', async () => {
  it = await open('rewritten', { isWatched: true });
  expect(it.lines()).toEqual([]);
  const chunks = it.page.all('[data-chunk]');
  expect(chunks).toHaveLength(200);
  expect(chunks[0]?.style.getPropertyValue('--lines')).toBe('80');
  expect(it.view().textContent).toContain('"item-7999": cost(');
  const [watch] = it.watches as [Seen];
  expect([watch.root, watch.targets.size]).toEqual([it.view(), 200]);
  // The buttons of the change come with its first lines.
  expect(it.page.all('button').some((each) => each.textContent === 'Roll back')).toBe(false);
  watch.come([chunks[0] as Element]);
  it.page.flush();
  expect([it.lines().length, watch.targets.size]).toEqual([80, 199]);
  expect(it.button('Roll back')).toBeDefined();
  // Side by side the other chunks wait in both columns.
  it[Symbol.dispose]();
  it = await open('rewritten', {
    isWatched: true,
    width: 1000,
    kept: new Map([['lol.diff.sides', 'yes']]),
  });
  const [first] = it.page.all('[data-chunk]') as [Element];
  const plain = first.querySelectorAll('div').filter((each) => isOf(each, 'plain'));
  expect(plain.map((each) => each.textContent.split('\n').length)).toEqual([80, 80]);
  it.to({ was: 'a\n', now: 'b\n' });
  // Those that are gone are not waited for.
  expect(it.watches[0]?.targets.size).toBe(1);
});
