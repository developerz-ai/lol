import { describe, expect, test } from 'bun:test';
import { lineOf, readDraft, situationOf, together, usualAs, withPath, writeDraft } from './compose';

describe('lineOf', () => {
  test('nothing typed is nothing sent', () => {
    expect(lineOf(' \n ', 'goal', 'free')).toBe('');
  });

  test('work is a /goal, unless it says itself what it is', () => {
    expect(lineOf(' fix the cart\nand test it ', 'goal', 'free')).toBe(
      '/goal fix the cart\nand test it',
    );
    expect(lineOf('/planx the cart', 'goal', 'free')).toBe('/planx the cart');
    expect(lineOf('/clear', 'goal', 'free')).toBe('/clear');
    expect(lineOf('!git status', 'goal', 'free')).toBe('!git status');
    expect(lineOf('/src/cart.ts is wrong', 'goal', 'free')).toBe('/goal /src/cart.ts is wrong');
  });

  test('a message is what was typed, and so is every word to a lol that works', () => {
    expect(lineOf('why?', 'message', 'free')).toBe('why?');
    expect(lineOf('also the docs', 'goal', 'running')).toBe('also the docs');
    expect(lineOf('another thing', 'goal', 'paused')).toBe('/goal another thing');
  });
});

test('each state has its situation and what is usual in it', () => {
  const of = (state: Parameters<typeof situationOf>[0]['state']) => situationOf({ state });
  expect((['queued', 'starting', 'working', 'asking', 'parked'] as const).map(of)).toEqual(
    Array(5).fill('running'),
  );
  expect((['paused', 'blocked', 'stopped'] as const).map(of)).toEqual(Array(3).fill('paused'));
  expect((['idle', 'done', 'ended'] as const).map(of)).toEqual(['free', 'free', 'ended']);
  expect((['running', 'paused', 'ended', 'free'] as const).map(usualAs)).toEqual([
    'message',
    'message',
    'message',
    'goal',
  ]);
});

test('a path stands apart from the words around it', () => {
  expect(withPath('', 'a.png')).toBe('@a.png ');
  expect(withPath('see', 'a.png')).toBe('see @a.png ');
  expect(withPath('see\n', 'a.png')).toBe('see\n@a.png ');
});

test('words are one text in the field, a command stands alone', () => {
  const apart: readonly string[] = [];
  expect(together(['', ''])).toEqual({ text: '', apart });
  expect(together(['the docs', '', 'and /src/a.ts'])).toEqual({
    text: 'the docs\nand /src/a.ts',
    apart,
  });
  expect(together(['/effort high', ''])).toEqual({ text: '/effort high', apart });
  for (const [one, two] of [
    ['/effort high', 'check the tests'],
    ['check the tests', '/clear'],
    ['!git status', 'check the tests'],
  ] as const) {
    expect(together([one, two])).toEqual({ text: two, apart: [one] });
  }
});

describe('drafts', () => {
  const memory = () => {
    const all = new Map<string, string>();
    return {
      all,
      getItem: (key: string) => all.get(key) ?? null,
      setItem: (key: string, value: string) => void all.set(key, value),
      removeItem: (key: string) => void all.delete(key),
    };
  };

  test('come back, each to its task, and are gone once empty', () => {
    const store = memory();
    writeDraft(() => store, 'r/1', { text: 'half a line', as: 'message' });
    expect(readDraft(() => store, 'r/1')).toEqual({ text: 'half a line', as: 'message', sent: [] });
    expect(readDraft(() => store, 'r/2')).toEqual({ text: '', sent: [] });
    writeDraft(() => store, 'r/1', { text: '' });
    expect(store.all.size).toBe(0);
  });

  test('a line that was sent and not answered is kept beside what was typed since', () => {
    const store = memory();
    writeDraft(() => store, 'r/1', { text: '', sent: ['go on'] });
    expect(readDraft(() => store, 'r/1')).toEqual({ text: '', as: undefined, sent: ['go on'] });
    writeDraft(() => store, 'r/1', { text: '', sent: [] });
    expect(store.all.size).toBe(0);
  });

  test('what is broken or not allowed is no draft and no error', () => {
    const store = memory();
    store.setItem('lol.draft.a', '{"text":7}');
    store.setItem('lol.draft.b', '{"text":"x","as":"shout"}');
    store.setItem('lol.draft.c', '{"te');
    expect(readDraft(() => store, 'a')).toEqual({ text: '', sent: [] });
    expect(readDraft(() => store, 'b')).toEqual({ text: 'x', as: undefined, sent: [] });
    expect(readDraft(() => store, 'c')).toEqual({ text: '', sent: [] });
    const shut = (): never => {
      throw new DOMException('no', 'SecurityError');
    };
    expect(readDraft(shut, 'a')).toEqual({ text: '', sent: [] });
    expect(() => writeDraft(shut, 'a', { text: 'x' })).not.toThrow();
  });
});
