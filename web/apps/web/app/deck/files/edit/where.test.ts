// Places in a text and on the page. Of the page there is as much here as these ask it for: nodes with
// words in them, one after the other.
import { afterAll, beforeAll, expect, test } from 'bun:test';
import type { Hunk } from '../diff/hunks';
import { repaint } from '../paint';
import { wayTo } from './file-head';
import { canHighlight, highlight } from './highlight';
import { createSight } from './sight';
import { nearest } from './strip';
import { columnsOf, nudge, offsetIn, placeIn, rangesIn } from './where';

interface Words {
  readonly data: string;
  readonly length: number;
}
interface Ends {
  readonly startContainer: Words;
  readonly startOffset: number;
  readonly endContainer: Words;
  readonly endOffset: number;
}

const words = (data: string): Words => ({ data, length: data.length });
const element = (...nodes: readonly Words[]) => ({
  nodes,
  contains: (node: Words): boolean => nodes.includes(node),
});
type Element = ReturnType<typeof element>;

const real = { ...globalThis } as Record<string, unknown>;
const NAMES = ['document', 'NodeFilter', 'StaticRange', 'Highlight', 'CSS', 'getComputedStyle'];
const highlights = new Map<string, Set<Ends>>();
let marked: Ends | undefined;
beforeAll(() => {
  Object.assign(globalThis, {
    NodeFilter: { SHOW_TEXT: 4 },
    getComputedStyle: () => ({ lineHeight: '20px' }),
    StaticRange: class {
      constructor(ends: Ends) {
        Object.assign(this, ends);
      }
    },
    Highlight: Set,
    CSS: { highlights },
    document: {
      createTreeWalker: ({ nodes }: Element) => {
        let at = -1;
        return {
          nextNode: () => nodes[++at] ?? null,
          get currentNode() {
            return nodes[at];
          },
        };
      },
      createRange: () => {
        let [within, node, at]: [Element | undefined, Words | undefined, number] = [
          ...([undefined, undefined, 0] as const),
        ];
        return {
          setStart: (of: Element) => {
            within = of;
          },
          setEnd: (of: Words, offset: number) => {
            [node, at] = [of, offset];
          },
          toString: () => {
            const { nodes = [] } = within ?? {};
            const before = nodes.slice(0, nodes.indexOf(node as Words));
            return before.map(({ data }) => data).join('') + (node?.data.slice(0, at) ?? '');
          },
        };
      },
      getSelection: () => ({
        rangeCount: marked === undefined ? 0 : 1,
        getRangeAt: () => marked,
        setBaseAndExtent: (one: Words, from: number, other: Words, to: number) => {
          marked = {
            ...{ startContainer: one, startOffset: from },
            ...{ endContainer: other, endOffset: to },
          };
        },
        toString: () => 'marked',
      }),
    },
  });
});
afterAll(() => {
  for (const name of NAMES) {
    if (real[name] === undefined) Reflect.deleteProperty(globalThis, name);
    else Object.assign(globalThis, { [name]: real[name] });
  }
});

/** `one[0]…two[3]`: where it begins and ends. */
const said = ({ startContainer, startOffset, endContainer, endOffset }: Ends): string =>
  `${startContainer.data}[${startOffset}]…${endContainer.data}[${endOffset}]`;
const saidOf = (all: Iterable<unknown>): readonly string[] =>
  [...all].map((one) => said(one as Ends));

test('a line is as wide as its signs: a tab up to the next stop, some over two, some over none', () => {
  expect(
    ['', 'abc', '\t', 'a\tb', 'ab\tc', '中文', '🚀!', 'e\u0301a', 'ü→'].map(columnsOf),
  ).toEqual([0, 3, 2, 3, 5, 4, 3, 2, 2]);
});

test('one scrolls by the least there is to do, and to the beginning of what is too long', () => {
  expect(nudge(5, 6, 0, 10)).toBe(0);
  expect(nudge(-3, 6, 0, 10)).toBe(-3);
  expect(nudge(8, 14, 0, 10)).toBe(4);
  expect(nudge(8, 40, 0, 10)).toBe(8);
});

test('words are found on the page also where a colour begins in the middle of them', () => {
  const page = element(words('const'), words(' '), words(''), words('name'), words(';'));
  const ranges = rangesIn(page as never, [
    { from: 1, to: 3 },
    { from: 4, to: 7 },
    { from: 10, to: 11 },
  ]);
  expect(saidOf(ranges)).toEqual(['const[1]…const[3]', 'const[4]…name[1]', ';[0]…;[1]']);
  // What is not there any more is no range.
  expect(rangesIn(page as never, [{ from: 9, to: 20 }])).toEqual([]);
});

test('from a place in the text to one on the page, and back', () => {
  const [one, two] = [words('one'), words('two')];
  const page = element(one, two);
  expect(placeIn(page as never, 0) as unknown).toEqual({ node: one, at: 0 });
  expect(placeIn(page as never, 5) as unknown).toEqual({ node: two, at: 2 });
  expect(placeIn(page as never, 50) as unknown).toEqual({ node: two, at: 3 });
  expect(placeIn(element() as never, 1)).toBeUndefined();
  expect(offsetIn(page as never, two as never, 2)).toBe(5);
  expect(offsetIn(page as never, words('two') as never, 2)).toBeUndefined();
});

test('what is marked is so in the parts that are on the page, and gone with its name', () => {
  const [above, below] = [element(words('a b\n')), element(words('b b'))];
  const boxes = [
    { element: above as never, from: 0, to: 4 },
    // The part between them was not in sight yet.
    { element: below as never, from: 10, to: 13 },
  ];
  const at = (from: number) => ({ from, to: from + 1 });
  expect(canHighlight()).toBe(true);
  highlight('lol-find', boxes, [at(2), at(5), at(8), at(10), at(12), at(20)]);
  expect(saidOf(highlights.get('lol-find') ?? [])).toEqual([
    'a b\n[2]…a b\n[3]',
    'b b[0]…b b[1]',
    'b b[2]…b b[3]',
  ]);
  highlight('lol-find', boxes, []);
  expect(highlights.has('lol-find')).toBe(false);
  // Without it nothing is marked, and nothing breaks.
  const own = globalThis.Highlight;
  Reflect.deleteProperty(globalThis, 'Highlight');
  highlight('lol-find', boxes, [at(2)]);
  expect([canHighlight(), highlights.size]).toEqual([false, 0]);
  globalThis.Highlight = own;
});

test('a caret beyond the edge is brought into sight, and with some lines around it when one goes there', () => {
  const text = Array.from({ length: 50 }, (_, n) => `${n} ${'x'.repeat(100)}`).join('\n');
  const view = { scrollTop: 0, scrollLeft: 0, clientHeight: 200, clientWidth: 300 };
  const ruler = { offsetLeft: 50, getBoundingClientRect: () => ({ width: 10 }) };
  const painted = repaint(text, undefined);
  const all = element(words(text));
  const sight = createSight(() => ({ view, ruler, all, painted }) as never);
  const at = (line: number, column = 0) => {
    const from = (painted.starts[line] ?? 0) + column;
    return { from, to: from };
  };
  sight.reveal(at(3), false);
  expect(view).toMatchObject({ scrollTop: 0, scrollLeft: 0 });
  sight.reveal(at(12, 80), false);
  // Below it there is room for one more line, and beside it for two more letters.
  expect(view).toMatchObject({ scrollTop: 100, scrollLeft: 570 });
  sight.reveal(at(12), false);
  expect(view.scrollLeft).toBe(0);
  sight.reveal(at(40), true);
  expect(view.scrollTop).toBe(800 - 200 / 3);
  expect(sight.isIn(at(40).from)).toBe(true);
  expect(sight.isIn(at(0).from)).toBe(false);
  view.scrollTop = 90;
  expect(sight.top()).toBe(at(5).from);
  // What is marked: none, elsewhere on the page, and in here.
  expect(sight.marked()).toBeUndefined();
  sight.mark({ from: 2, to: 6 });
  expect([sight.marked(), sight.words()]).toEqual([{ from: 2, to: 6 }, 'marked']);
  marked = { ...(marked as Ends), startContainer: words('elsewhere') };
  expect([sight.marked(), sight.words()]).toEqual([undefined, '']);
});

test('another text comes, and the lines in sight and what is marked are the same ones', () => {
  const view = { scrollTop: 40, scrollLeft: 0, clientHeight: 200, clientWidth: 300 };
  let painted = repaint('a\nb\nc one\nd\n', undefined);
  let all = element(words(painted.text));
  const sight = createSight(() => ({ view, ruler: undefined, all, painted }) as never);
  sight.mark({ from: 6, to: 9 });
  sight.still(() => {
    painted = repaint('new\na\nb\nc one\nd\n', undefined);
    all = element(words(painted.text));
  });
  expect(view.scrollTop).toBe(60);
  expect(sight.marked()).toEqual({ from: 10, to: 13 });
});

test('of the changes the one nearest to a press is meant', () => {
  const at = (from: number, to: number): Hunk => ({ was: [0, 0], now: [from, to] });
  const hunks = [at(2, 4), at(10, 10), at(30, 40)];
  expect([0, 3, 6, 8, 19, 21, 35, 99].map((line) => nearest(hunks, line))).toEqual([
    0, 0, 0, 1, 1, 2, 2, 2,
  ]);
});

test('the way to a file begins at its repository, or at the top', () => {
  const plain = (path: string, root?: string): string =>
    wayTo(path, root).replaceAll('\u00a0', ' ');
  expect(plain('/w/shop/src/a/b.ts', '/w/shop')).toBe('src / a');
  expect(plain('/w/shop/b.ts', '/w/shop')).toBe('');
  expect(plain('/etc/ssh/config')).toBe('etc / ssh');
  expect(plain('/w/shopping/b.ts', '/w/shop')).toBe('w / shopping');
});
