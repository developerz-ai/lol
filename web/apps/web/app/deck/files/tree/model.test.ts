// The tree over a server that a test holds in its hand: what is made, moved and thrown away there,
// and what of the window goes along with it.
import { afterAll, afterEach, expect, mock, test } from 'bun:test';
import type { Problem } from '@web/protocol';
import type { Deck } from '../../store/types';

// The browser's Solid: under `bun test` its name answers the server's, where nothing reacts.
mock.module('solid-js', () => require('../../../../../../node_modules/solid-js/dist/solid.js'));
const { createRoot, flush, createSignal } = await import('solid-js');
const { createTreeModel } = await import('./model');
const { createFilesState } = await import('../window-state');
const { createReposHere } = await import('../repos-here');
const { relayError } = await import('../../store/error');
const { draftOf, keepDraft, unsavedOn } = await import('../drafts');
const { texts } = await import('../places');

const host = {
  visibilityState: 'visible',
  addEventListener: () => {},
  removeEventListener: () => {},
};
const own = (['document', 'window', 'sessionStorage'] as const).map(
  (name) => [name, Object.getOwnPropertyDescriptor(globalThis, name)] as const,
);
const set = (name: string, value: unknown): void => {
  Object.defineProperty(globalThis, name, { configurable: true, value });
};
set('document', host);
set('window', host);
set('sessionStorage', { getItem: () => null, setItem: () => {} });
afterAll(() => {
  for (const [name, was] of own) {
    if (was === undefined) Reflect.deleteProperty(globalThis, name);
    else Object.defineProperty(globalThis, name, was);
  }
});

const settled = async (): Promise<void> => {
  for (let turn = 0; turn < 6; turn += 1) {
    await Bun.sleep(0);
    flush();
  }
};

let count = 0;
let stop = (): void => {};
afterEach(() => stop());

/** `/w` with these files, by their paths. */
const windowOn = async (...paths: readonly string[]) => {
  count += 1;
  const box = `r/${count}`;
  const files = new Set(paths);
  const dirs = new Set<string>();
  const asked: string[] = [];
  let refusal: string | undefined;
  let code = 'exists';
  const calls: Record<string, (input: Record<string, string>) => unknown> = {
    'files.list': ({ dir = '' }) => {
      const under = [...files, ...[...dirs].map((each) => `${each}/`)]
        .filter((path) => path.startsWith(`${dir}/`))
        .map((path) => path.slice(dir.length + 1))
        .filter((path) => path !== '');
      const names = [...new Set(under.map((path) => path.split('/')[0] ?? ''))].sort();
      const kindOf = (name: string) =>
        files.has(`${dir}/${name}`) ? ('file' as const) : ('dir' as const);
      const entries = names.map((name) => ({ name, kind: kindOf(name), size: 1 }));
      return {
        dir,
        entries: entries.toSorted((a, b) => a.kind.localeCompare(b.kind)),
        more: false,
      };
    },
    'files.make': ({ path = '', kind }) => void (kind === 'dir' ? dirs : files).add(path),
    'files.move': ({ from = '', to = '' }) => {
      for (const path of [...files]) {
        if (path !== from && !path.startsWith(`${from}/`)) continue;
        files.delete(path);
        files.add(to + path.slice(from.length));
      }
    },
    'files.delete': ({ path = '' }) => {
      for (const each of [...files]) {
        if (each === path || each.startsWith(`${path}/`)) files.delete(each);
      }
    },
    'files.restore': ({ path = '' }) => void files.add(path),
  };
  const deck = {
    call: async (_: string, name: string, input: Record<string, string>) => {
      if (name !== 'files.list') asked.push([name, ...Object.values(input).slice(1)].join(' '));
      if (refusal !== undefined && name !== 'files.list') {
        throw relayError({ code, message: refusal } as Problem);
      }
      return calls[name]?.(input) ?? null;
    },
  } as unknown as Pick<Deck, 'call'>;
  const touched: string[] = [];
  let forgotten = 0;
  const made = createRoot((dispose) => {
    stop = dispose;
    const later = (run: () => void) => {
      run();
      return () => {};
    };
    const state = createFilesState({ name: 'files', box, of: `${box}/t`, dir: '/w' }, later);
    const [said] = createSignal({ files: [], more: false });
    const repos = {
      said,
      hold: () => () => {},
      touched: (_: string, each: readonly string[]) => touched.push(...each),
    };
    const here = createReposHere(repos, box, state.dir);
    const names = {
      forget: () => {
        forgotten += 1;
      },
    };
    const unsavedAt = (path: string): string => `unsaved at ${path}`;
    const of = { deck, box, repos, here, state, names, unsavedAt };
    return { state, model: createTreeModel(of) };
  });
  await settled();
  const { model, state } = made;
  return {
    ...made,
    box,
    asked,
    touched,
    files,
    dirs,
    forgotten: () => forgotten,
    refuse: (why: string | undefined, as = 'exists') => {
      refusal = why;
      code = as;
    },
    rows: () =>
      model
        .shown()
        .rows.map((row) => ('name' in row ? `${' '.repeat(row.level)}${row.name}` : row.kind)),
    tabs: () => state.place().tabs.map(({ path }) => path),
    item: (path: string) => {
      const found = model.itemAt(path);
      if (found === undefined) expect.unreachable(`no row for ${path}`);
      return found;
    },
  };
};

test('a chain opens with all of its folders, so that it stays open when something comes beside one', async () => {
  const it = await windowOn('/w/a/b/c/x', '/w/z');
  expect(it.rows()).toEqual(['a', 'z']);
  it.model.toggle(it.item('/w/a'), true);
  await settled();
  expect(it.rows()).toEqual(['a/b/c', ' x', 'z']);
  expect(it.item('/w/a/b').path).toBe('/w/a/b/c');
  it.files.add('/w/a/new');
  await it.model.folders.again(['/w/a']);
  await settled();
  expect(it.rows()).toEqual(['a', ' b/c', '  x', ' new', 'z']);
  it.model.foldAll();
  await settled();
  expect(it.rows()).toEqual(['a', 'z']);
});

test('a new file makes the folders on the way, and is open; a folder is unfolded', async () => {
  const it = await windowOn('/w/src/a', '/w/z');
  it.model.begin('file', '/w/src');
  await settled();
  expect(it.rows()).toEqual(['src', 'field', ' a', 'z']);
  const field = it.model.field();
  if (field === undefined) expect.unreachable('no field');
  await it.model.name(field, '/w/src/in/new.ts');
  await settled();
  expect(it.asked).toEqual(['files.make /w/src/in/new.ts file']);
  expect(it.rows()).toEqual(['src', ' in', '  new.ts', ' a', 'z']);
  expect([it.state.open(), it.model.stop()?.path]).toEqual([
    '/w/src/in/new.ts',
    '/w/src/in/new.ts',
  ]);
  expect(it.state.place().tabs[0]?.isKept).toBe(true);
  expect(it.state.toOf('/w/src/in/new.ts')).toBeDefined();
  expect([it.touched, it.forgotten()]).toEqual([['/w/src/in/new.ts'], 1]);
  it.model.begin('dir', '/w');
  await it.model.name({ kind: 'dir', dir: '/w' }, '/w/empty');
  await settled();
  expect(it.rows().slice(0, 2)).toEqual(['empty', 'note']);
  expect(it.state.open()).toBe('/w/src/in/new.ts');
});

test('refused, the field stays and nothing has changed', async () => {
  const it = await windowOn('/w/a');
  it.model.rename(it.item('/w/a'));
  await settled();
  expect(it.rows()).toEqual(['field']);
  it.refuse('taken');
  const field = it.model.field();
  if (field === undefined) expect.unreachable('no field');
  await expect(it.model.name(field, '/w/b')).rejects.toThrow('taken');
  await settled();
  expect(it.model.field()).toEqual(field);
  // Its own name is no other one: nobody is asked.
  it.asked.length = 0;
  await it.model.name(field, '/w/a');
  await settled();
  expect([it.asked, it.rows()]).toEqual([[], ['a']]);
  it.model.rename(it.item('/w/a'));
  it.model.leave();
  await settled();
  expect(it.rows()).toEqual(['a']);
});

test('what is open in a folder that gets another name goes along, with what was typed in it', async () => {
  const it = await windowOn('/w/a/1', '/w/a/2', '/w/b/3');
  it.model.toggle(it.item('/w/a'), true);
  await settled();
  it.state.show('/w/b/3', { isKept: true });
  it.state.show('/w/a/1');
  const draft = { text: 'mine', stamp: 'x', ends: '\n' } as const;
  keepDraft(it.box, '/w/a/1', draft);
  texts.keep(it.box, '/w/a/1', { text: 'old', stamp: 'x', ends: '\n' });
  await it.model.deeds.move('/w/a', '/w/b/a');
  await settled();
  expect([it.tabs(), it.state.open()]).toEqual([['/w/b/3', '/w/b/a/1'], '/w/b/a/1']);
  expect([unsavedOn(it.box), draftOf(it.box, '/w/b/a/1')]).toEqual([['/w/b/a/1'], draft]);
  expect(texts.of(it.box, '/w/b/a/1')?.text).toBe('old');
  expect(it.rows()).toEqual(['b', ' a', '  1', '  2', ' 3']);
  expect(it.touched).toEqual(['/w/a', '/w/b/a']);
  await it.model.deeds.remove('/w/b/a', 'dir');
  await settled();
  expect([it.tabs(), it.state.open(), unsavedOn(it.box)]).toEqual([['/w/b/3'], '/w/b/3', []]);
  // The keys go to the row that has taken its place.
  expect([it.rows(), it.model.stop()?.path]).toEqual([['b', ' 3'], '/w/b/3']);
});

test('the end of a chain that is folded goes from its name when it is deleted', async () => {
  const it = await windowOn('/w/a/b/c/x', '/w/z');
  it.model.toggle(it.item('/w/a'), true);
  await settled();
  it.model.toggle(it.item('/w/a'), false);
  await settled();
  expect(it.rows()).toEqual(['a/b/c', 'z']);
  // What it was in stays, with nothing in it.
  it.dirs.add('/w/a/b');
  await it.model.deeds.remove('/w/a/b/c', 'dir');
  await settled();
  expect(it.rows()).toEqual(['a/b', 'z']);
});

test('the last row leaves the keys to the one before it', async () => {
  const it = await windowOn('/w/a', '/w/b');
  await it.model.deeds.remove('/w/b', 'file');
  await settled();
  expect(it.model.stop()?.path).toBe('/w/a');
  await it.model.deeds.remove('/w/a', 'file');
  await settled();
  expect([it.rows(), it.model.stop()]).toEqual([['note'], undefined]);
});

test('rolled back, what was typed goes and the file is drawn from the start', async () => {
  const it = await windowOn('/w/a');
  it.state.show('/w/a');
  flush();
  const front = it.state.front();
  keepDraft(it.box, '/w/a', { text: 'mine', stamp: 'x', ends: '\n' });
  await it.model.deeds.restore('/w/a', 7);
  await settled();
  expect([unsavedOn(it.box), it.asked]).toEqual([[], ['files.restore /w/a 7']]);
  expect(it.state.front()).not.toBe(front);
  expect(it.state.front()?.path).toBe('/w/a');
});

test('refused as it is another one by now, nothing goes here, and folder and git are asked again', async () => {
  const it = await windowOn('/w/a', '/w/b');
  it.state.show('/w/a', { isKept: true });
  const draft = { text: 'mine', stamp: 'x', ends: '\n' } as const;
  keepDraft(it.box, '/w/a', draft);
  it.refuse('another one', 'changed');
  // Meanwhile somebody has made a folder of it.
  it.files.delete('/w/a');
  it.files.add('/w/a/new');
  await expect(it.model.deeds.remove('/w/a', 'file')).rejects.toThrow('another one');
  await settled();
  expect(it.asked).toEqual(['files.delete /w/a file']);
  expect([it.tabs(), draftOf(it.box, '/w/a')]).toEqual([['/w/a'], draft]);
  expect([it.item('/w/a').kind, it.touched, it.forgotten()]).toEqual(['dir', ['/w/a'], 1]);
  await expect(it.model.deeds.restore('/w/b', 7)).rejects.toThrow('another one');
  expect([it.asked.at(-1), it.touched]).toEqual(['files.restore /w/b 7', ['/w/a', '/w/b']]);
  // Nor is the row left there of one that is gone altogether.
  it.refuse('not there', 'not_found');
  it.files.delete('/w/b');
  await expect(it.model.deeds.remove('/w/b', 'file')).rejects.toThrow('not there');
  await settled();
  expect(it.rows()).not.toContain('b');
  it.touched.length = 2;
  // Any other refusal says nothing of what is there.
  it.refuse('no');
  await expect(it.model.deeds.remove('/w/b', 'file')).rejects.toThrow('no');
  expect(it.touched).toHaveLength(2);
  keepDraft(it.box, '/w/a', undefined);
});

test('nothing is moved over what was typed in a file that is gone', async () => {
  const it = await windowOn('/w/a', '/w/dir/x');
  const draft = (text: string) => ({ text, stamp: 'x', ends: '\n' }) as const;
  // The agent has deleted this one while somebody had typed in it.
  keepDraft(it.box, '/w/b', draft('of b'));
  keepDraft(it.box, '/w/a', draft('of a'));
  flush();
  await expect(it.model.deeds.move('/w/a', '/w/b')).rejects.toThrow('unsaved at /w/b');
  await expect(it.model.deeds.move('/w/dir', '/w/b')).rejects.toThrow('unsaved at /w/b');
  expect(it.asked).toEqual([]);
  expect([draftOf(it.box, '/w/a')?.text, draftOf(it.box, '/w/b')?.text]).toEqual(['of a', 'of b']);
  // In a folder that is to take the name of one that was there.
  keepDraft(it.box, '/w/old/x', draft('of x'));
  flush();
  await expect(it.model.deeds.move('/w/dir', '/w/old')).rejects.toThrow('unsaved at /w/old/x');
  // Typed while the server was at it: then both stay, each under its own name.
  keepDraft(it.box, '/w/b', undefined);
  flush();
  const move = it.model.deeds.move('/w/a', '/w/b');
  keepDraft(it.box, '/w/b', draft('typed just now'));
  await move;
  await settled();
  expect(it.asked).toEqual(['files.move /w/a /w/b']);
  expect([draftOf(it.box, '/w/a')?.text, draftOf(it.box, '/w/b')?.text]).toEqual([
    'of a',
    'typed just now',
  ]);
  for (const path of ['/w/a', '/w/b', '/w/old/x']) keepDraft(it.box, path, undefined);
});

test('a row is dropped where it is not yet, and never in itself', async () => {
  const it = await windowOn('/w/a/b/1', '/w/a/2', '/w/c');
  const { model } = it;
  expect(model.landing(it.item('/w/c'), '/w/a')).toBe('/w/a/c');
  expect(model.landing(it.item('/w/c'), '/w')).toBeUndefined();
  expect(model.landing(it.item('/w/a'), '/w/a/b')).toBeUndefined();
  expect(model.landing(it.item('/w/a'), '/w/a')).toBeUndefined();
});
