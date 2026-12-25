import { describe, expect, test } from 'bun:test';
import { type Desk, keepDesk, namer, nextTo, readDesk, settled, tabOf } from './desk';
import { type Fork, split } from './split';

const s12 = split('s1', 's1', 'row', 's2');

describe('what there is, in the tabs somebody made', () => {
  test('what is new gets a tab of its own, what is gone leaves its pane to the neighbour', () => {
    expect(settled([], ['agent', 'term', 's1'])).toEqual(['agent', 'term', 's1']);
    expect(settled([s12], ['agent', 'term', 's1', 's2', 's3'])).toEqual([
      'agent',
      'term',
      s12,
      's3',
    ]);
    expect(settled([s12], ['agent', 'term', 's2'])).toEqual(['agent', 'term', 's2']);
    expect(settled([s12], [])).toEqual([]);
  });

  test('tabs stand in the order of what is first in them', () => {
    const agent = split('agent', 'agent', 'row', 's2');
    expect(settled([split('s3', 's3', 'row', 's1'), agent], ['agent', 's1', 's2', 's3'])).toEqual([
      agent,
      split('s3', 's3', 'row', 's1'),
    ]);
  });

  test('a tab that did not change is the same object', () => {
    expect(settled([s12], ['s1', 's2'])[0]).toBe(s12);
  });
});

test('the tab in front is the one that holds the pane', () => {
  expect(tabOf(['agent', s12], 's2')).toBe(s12);
  expect(tabOf(['agent', s12], 'x')).toBeUndefined();
});

describe('after a pane went', () => {
  const there = new Set(['agent', 'term', 's1', 's2', 's3']);
  const without = (...gone: string[]) => new Set([...there].filter((id) => !gone.includes(id)));

  test('its neighbour is in front', () => {
    expect(nextTo([s12], 's2', without('s2'), ['agent'])).toBe('s1');
    // Both went at once, and the third of the three stays.
    const three = split(s12, 's2', 'column', 's3');
    expect(nextTo([three], 's3', without('s3', 's2'), ['agent'])).toBe('s1');
  });

  test('without one it is what was in front before', () => {
    expect(nextTo([], 's3', without('s3', 's2'), ['term', 's1', 's2', 's3'])).toBe('s1');
    expect(nextTo([], 's3', without('s3'), [])).toBe('agent');
    expect(nextTo([s12], 's1', new Set(), ['s1'])).toBeUndefined();
  });
});

describe('kept in the browser', () => {
  const memory = (first?: string) => {
    const kept = new Map<string, string>();
    if (first !== undefined) kept.set('lol.desks', first);
    return {
      kept,
      store: () => ({
        getItem: (key: string) => kept.get(key) ?? null,
        setItem: (key: string, value: string) => void kept.set(key, value),
      }),
    };
  };

  test('nothing that cannot be read is an error, and storage may be switched off', () => {
    for (const text of ['', '{', 'null', '7', '[["r/a", 5]]', '[["r/a", [{"way":"row"}]]]']) {
      expect(readDesk(memory(text).store, 'r/a')).toEqual([]);
    }
    const off = () => {
      throw new Error('The browser says no.');
    };
    expect(readDesk(off, 'r/a')).toEqual([]);
    expect(() => keepDesk(off, 'r/a', [s12])).not.toThrow();
  });

  test('only what was split is kept, and it comes back', () => {
    const { store, kept } = memory();
    const desk: Desk = ['agent', { ...(s12 as Fork), at: 0.3 }, 's3'];
    keepDesk(store, 'r/a', desk);
    expect(readDesk(store, 'r/a')).toEqual([{ ...(s12 as Fork), at: 0.3 }]);
    expect(readDesk(store, 'r/b')).toEqual([]);
    keepDesk(store, 'r/a', ['agent', 's1']);
    expect(kept.get('lol.desks')).toBe('[]');
  });

  test('a pane in two tabs is taken once', () => {
    const { store } = memory(JSON.stringify([['r/a', [s12, split('s2', 's2', 'row', 's3')]]]));
    expect(readDesk(store, 'r/a')).toEqual([s12]);
  });

  test('of many the ones changed last stay', () => {
    const { store, kept } = memory();
    for (let n = 0; n < 60; n += 1) keepDesk(store, `r/${n}`, [s12]);
    keepDesk(store, 'r/20', [split('a', 'a', 'row', 'b')]);
    keepDesk(store, 'r/60', [s12]);
    expect(readDesk(store, 'r/0')).toEqual([]);
    expect(readDesk(store, 'r/20')).toHaveLength(1);
    expect(JSON.parse(kept.get('lol.desks') ?? '')).toHaveLength(50);
  });
});

test('two of one name get numbers, and keep them when another one goes', () => {
  const names = namer();
  const shell = (id: string, base = 'Shell') => ({ id, base });
  expect(names([shell('a'), shell('b'), shell('c', 'htop')])).toEqual(['Shell', 'Shell 2', 'htop']);
  expect(names([shell('b'), shell('c', 'htop')])).toEqual(['Shell 2', 'htop']);
  expect(names([shell('b'), shell('d'), shell('c')])).toEqual(['Shell 2', 'Shell', 'Shell 3']);
});
