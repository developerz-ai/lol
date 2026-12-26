import { afterEach, describe, expect, mock, test } from 'bun:test';
import type { PaneId } from './desk';
import type { DeskInput } from './desk-state';
import { panesOf } from './split';

// The browser's Solid: under `bun test` its name answers the server's, where nothing reacts.
mock.module('solid-js', () => require('../../../../../node_modules/solid-js/dist/solid.js'));
const { createRoot, createSignal, flush } = await import('solid-js');
const { createDesk } = await import('./desk-state');

const stops: (() => void)[] = [];
afterEach(() => {
  for (const stop of stops.splice(0)) stop();
});

const later = async (): Promise<void> => {
  for (let turn = 0; turn < 8; turn += 1) {
    flush();
    await Promise.resolve();
  }
  flush();
};

/** A page with these panes, over a relay that does what it is asked when the test says so. */
const open = (first: readonly PaneId[], asked: PaneId, kept = new Map<string, string>()) =>
  createRoot((dispose) => {
    stops.push(dispose);
    /** The place of a shell that is on its way has a name of its own each time. */
    const isFresh = (pane: PaneId): boolean => pane.startsWith('new:');
    const [listed, setListed] = createSignal(first, { ownedWrite: true });
    const [place, setPlace] = createSignal(asked, { ownedWrite: true });
    const log: string[] = [];
    const errors: unknown[] = [];
    const starts: { readonly yes: (id: string) => void; readonly no: (why: Error) => void }[] = [];
    let refuses = false;
    const input: DeskInput = {
      of: 'r/task',
      listed,
      asked: place,
      go: (pane) => {
        log.push(`go ${pane}`);
        setPlace(pane);
      },
      empty: () => void log.push('empty'),
      start: (like) => {
        log.push(`start like ${like}`);
        return new Promise((yes, no) => starts.push({ yes, no }));
      },
      typed: (fresh, made) => void log.push(`typed at ${isFresh(fresh)}: ${made}`),
      end: async (pane) => {
        log.push(`end ${pane}`);
        if (refuses) throw new Error('no');
      },
      fail: (error) => void errors.push(error),
      store: () => ({
        getItem: (key) => kept.get(key) ?? null,
        setItem: (key, value) => void kept.set(key, value),
      }),
    };
    const desk = createDesk(input);
    flush();
    return {
      desk,
      log,
      errors,
      kept,
      starts,
      place,
      list: (next: readonly PaneId[]) => {
        setListed(next);
        flush();
      },
      ask: (pane: PaneId) => {
        setPlace(pane);
        flush();
      },
      refuse: (no: boolean) => {
        refuses = no;
      },
      leave: dispose,
      shape: () =>
        desk.tabs().map((tab) =>
          panesOf(tab)
            .map((pane) => (isFresh(pane) ? 'new' : pane))
            .join('|'),
        ),
      fresh: () => desk.tabs().flatMap(panesOf).find(isFresh) ?? '',
    };
  });

const TASK = ['agent', 'term', 'r/1'];

describe('a split', () => {
  test('that is refused leaves everything as it was, and says so', async () => {
    const it = open(TASK, 'r/1');
    void it.desk.split('row');
    flush();
    expect(it.shape()).toEqual(['agent', 'term', 'r/1|new']);
    expect(it.desk.busy()).toBe(true);
    it.starts[0]?.no(new Error('no'));
    await later();
    expect(it.shape()).toEqual(TASK);
    expect(it.desk.front()).toBe('r/1');
    expect(it.errors).toHaveLength(1);
    expect(it.kept.size).toBe(0);
  });

  test('has its place at once, and the terminal in it when it is there', async () => {
    const it = open(TASK, 'r/1');
    void it.desk.split('column');
    // Pressed twice it is still one.
    void it.desk.split('column');
    flush();
    expect(it.desk.front()).toBe(it.fresh());
    expect(it.desk.isComing(it.fresh())).toBe(true);
    // The relay tells of it before it answers: no tab of its own comes and goes.
    it.list([...TASK, 'r/2']);
    expect(it.shape()).toEqual(['agent', 'term', 'r/1|new']);
    it.starts[0]?.yes('r/2');
    await later();
    expect(it.shape()).toEqual(['agent', 'term', 'r/1|r/2']);
    expect(it.log).toEqual(['start like r/1', 'typed at true: r/2', 'go r/2']);
    expect(it.desk.front()).toBe('r/2');
    expect(it.desk.busy()).toBe(false);
  });

  test('does not pull somebody back who went on', async () => {
    const it = open(TASK, 'r/1');
    void it.desk.split('row');
    flush();
    it.desk.enter('agent');
    it.starts[0]?.yes('r/2');
    it.list([...TASK, 'r/2']);
    await later();
    expect(it.desk.front()).toBe('agent');
    expect(it.shape()).toContain('r/1|r/2');
  });

  test('on its way it is chosen as any other, and the address never names it', async () => {
    const it = open(TASK, 'r/1');
    void it.desk.split('row');
    flush();
    expect(it.desk.move('left')).toBe('r/1');
    flush();
    expect(it.desk.move('right')).toBe(it.fresh());
    flush();
    expect(it.desk.front()).toBe(it.fresh());
    it.starts[0]?.yes('r/2');
    it.list([...TASK, 'r/2']);
    await later();
    expect(it.desk.front()).toBe('r/2');
    expect(it.log.filter((line) => line.startsWith('go'))).toEqual(['go r/2']);
  });

  test('beside one that ends meanwhile it has the keys, and still no address', async () => {
    const it = open(TASK, 'r/1');
    void it.desk.split('row');
    flush();
    it.desk.enter('r/1');
    it.list(['agent', 'term']);
    expect(it.desk.front()).toBe(it.fresh());
    it.starts[0]?.yes('r/2');
    it.list(['agent', 'term', 'r/2']);
    await later();
    expect(it.log.filter((line) => line.startsWith('go'))).toEqual(['go r/2']);
  });

  test('refused after a line was moved: that stays moved, and a reload shows the same', async () => {
    const it = open(
      [...TASK, 'r/2'],
      'r/1',
      new Map([
        [
          'lol.desks',
          JSON.stringify([['r/task', [{ way: 'row', at: 0.5, first: 'r/1', second: 'r/2' }]]]),
        ],
      ]),
    );
    void it.desk.split('column');
    flush();
    it.desk.drag('', 0.3, true);
    flush();
    // A page that is closed now has only what is there.
    expect(it.kept.get('lol.desks')).not.toContain('new:');
    it.starts[0]?.no(new Error('no'));
    await later();
    const tree = { way: 'row', at: 0.3, first: 'r/1', second: 'r/2' };
    expect(it.desk.tab()).toEqual(tree as never);
    expect(open([...TASK, 'r/2'], 'r/1', it.kept).desk.tab()).toEqual(tree as never);
  });

  test('two pages wait for two terminals: what is typed for one is not for the other', () => {
    const [one, two] = [open(TASK, 'r/1'), open(['r/8'], 'r/8')];
    void one.desk.split('row');
    void two.desk.split('row');
    flush();
    expect(one.fresh()).not.toBe(two.fresh());
  });

  test('somebody who left the page is not called back, and what they typed does not run', async () => {
    const it = open(TASK, 'r/1');
    void it.desk.split('row');
    flush();
    it.leave();
    it.starts[0]?.yes('r/2');
    await later();
    expect(it.log).toEqual(['start like r/1', 'typed at true: undefined']);
    // It stands where it was asked for when they are back.
    const again = open([...TASK, 'r/2'], 'agent', it.kept);
    expect(again.shape()).toContain('r/1|r/2');
  });

  test('is there again after a reload, also before the relay has said a word', async () => {
    const first = open(TASK, 'agent');
    void first.desk.split('row');
    first.starts[0]?.yes('r/2');
    first.list([...TASK, 'r/2']);
    await later();
    const again = open(['agent', 'term'], 'r/2', first.kept);
    // The link names a shell that is not known yet: not a reason to change the address.
    expect(again.desk.front()).toBe('agent');
    expect(again.log).toEqual([]);
    again.list([...TASK, 'r/2']);
    expect(again.shape()).toEqual(['agent|r/2', 'term', 'r/1']);
    expect(again.desk.front()).toBe('r/2');
  });
});

describe('closing', () => {
  const pair = async () => {
    const it = open(TASK, 'r/1');
    void it.desk.split('row');
    it.starts[0]?.yes('r/2');
    it.list([...TASK, 'r/2']);
    await later();
    it.log.length = 0;
    return it;
  };

  test('gives room and keys to the neighbour at once, before the server has answered', async () => {
    const it = await pair();
    it.desk.close('r/2');
    flush();
    expect(it.shape()).toEqual(TASK);
    expect(it.desk.front()).toBe('r/1');
    expect(it.log).toEqual(['end r/2', 'go r/1']);
    it.list(TASK);
    await later();
    expect(it.log).toHaveLength(2);
  });

  test('that the server refuses brings it back, where it was', async () => {
    const it = await pair();
    it.refuse(true);
    it.desk.close('r/2');
    flush();
    expect(it.shape()).toEqual(TASK);
    await later();
    expect(it.shape()).toContain('r/1|r/2');
    expect(it.errors).toHaveLength(1);
  });

  test('a tab goes back to what was in front before it', async () => {
    const it = open([...TASK, 'r/2'], 'agent');
    it.ask('r/2');
    it.ask('term');
    it.ask('r/1');
    it.desk.close('r/1');
    flush();
    expect(it.place()).toBe('term');
  });

  test('the last one of a server leaves the page', () => {
    const it = open(['r/1'], 'r/1');
    // Closed on another device: nothing is asked of the server.
    it.list([]);
    expect(it.log).toEqual(['empty']);
  });
});

describe('one that broke', () => {
  test('stays when the relay has no word of it any more, and goes when it was read', async () => {
    const it = open(TASK, 'r/1');
    it.desk.broke('r/1');
    it.list(['agent', 'term']);
    expect(it.shape()).toEqual(TASK);
    expect(it.log).toEqual([]);
    it.desk.close('r/1');
    flush();
    expect(it.shape()).toEqual(['agent', 'term']);
    expect(it.log).toEqual(['go agent']);
  });

  test('gives its place to a new one; when that is refused it is here again', async () => {
    const it = open(TASK, 'r/1');
    it.desk.broke('r/1');
    void it.desk.anew('r/1');
    flush();
    expect(it.shape()).toEqual(['agent', 'term', 'new']);
    it.starts[0]?.no(new Error('no'));
    await later();
    expect(it.shape()).toEqual(TASK);
    void it.desk.anew('r/1');
    it.starts[1]?.yes('r/3');
    it.list([...TASK, 'r/3']);
    await later();
    expect(it.shape()).toEqual(['agent', 'term', 'r/3']);
    expect(it.log).toEqual([
      'start like r/1',
      'typed at true: undefined',
      'start like r/1',
      'typed at true: r/3',
      'go r/3',
      'end r/1',
    ]);
  });
});

test('keys move the focus and the size, a line follows the hand and is kept at the end', async () => {
  const it = open(TASK, 'r/1');
  expect(it.desk.move('left')).toBeUndefined();
  void it.desk.split('row');
  it.starts[0]?.yes('r/2');
  it.list([...TASK, 'r/2']);
  await later();
  expect(it.desk.move('left')).toBe('r/1');
  flush();
  expect(it.place()).toBe('r/1');
  it.desk.grow(1);
  flush();
  expect(it.desk.tab()).toMatchObject({ at: 0.55 });
  const stored = it.kept.get('lol.desks');
  expect(stored).toContain('0.55');
  it.desk.drag('', 0.3, false);
  flush();
  expect(it.desk.tab()).toMatchObject({ at: 0.3 });
  expect(it.kept.get('lol.desks')).toBe(stored ?? '');
  it.desk.drag('', 0.3, true);
  expect(it.kept.get('lol.desks')).toContain('0.3');
  expect(it.desk.lastIn(it.desk.tab() ?? '')).toBe('r/1');
});
