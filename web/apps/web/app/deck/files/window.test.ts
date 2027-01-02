// The files window as somebody comes to it: by a path in a terminal, by a name they type, or again
// after it was closed.
import { afterEach, expect, test } from '@ultimat3/testing';
import { type Driver, describeStage } from '../../../test/stage';
import { keyNames } from '../parts/key-names';
import { KEYS } from '../parts/keys-of';

const tab = new Map<string, string>();
const globals = {
  sessionStorage: {
    getItem: (key: string) => tab.get(key) ?? null,
    setItem: (key: string, value: string) => void tab.set(key, value),
  },
  getComputedStyle: () => ({ lineHeight: '20px', getPropertyValue: () => '' }),
};

const TREE: Readonly<Record<string, readonly string[]>> = {
  '': ['src/', 'docs/', 'notes.txt'],
  src: ['app/', 'main.ts'],
  'src/app': ['link.ts', 'link-sheet.ts', 'long.ts'],
  docs: ['web.md'],
};
const NAMES = Object.entries(TREE).flatMap(([dir, names]) =>
  names.filter((name) => !name.endsWith('/')).map((name) => (dir === '' ? name : `${dir}/${name}`)),
);
const text = (name: string): string =>
  Array.from({ length: 200 }, (_, n) => `${name} ${n + 1}`).join('\n');

const windows = (it: Driver): void => {
  const ID = 'home/9';
  const DIR = '/home/me/shop';
  const box = (): string => it.stage().deck.session(ID)?.box ?? '';
  const serve = (root: string): void => {
    const nameOf = (path: string): string => path.slice(root.length + 1);
    it.stage().answer('files.changed', () => ({
      files: [
        { path: `${DIR}/docs/web.md`, name: 'docs/web.md', state: 'changed' },
        { path: `${DIR}/src/old.ts`, name: 'src/old.ts', state: 'gone' },
      ],
      more: false,
    }));
    it.stage().answer('files.list', ({ dir }) => ({
      dir,
      entries: (TREE[nameOf(dir)] ?? []).map((name) =>
        name.endsWith('/')
          ? ({ name: name.slice(0, -1), kind: 'dir', size: 1 } as const)
          : ({ name, kind: 'file', size: 1 } as const),
      ),
      more: false,
    }));
    it.stage().answer('files.read', ({ path }) => ({ text: text(nameOf(path)), stamp: path }));
    it.stage().answer('files.names', () => ({ names: [...NAMES, 'src/old.ts'], more: false }));
  };
  type Files = Omit<Extract<ReturnType<Nav['sheet']>, { readonly name: 'files' }>, 'name' | 'box'>;
  type Nav = ReturnType<Driver['stage']>['nav'];
  const open = async (more: Partial<Files> = {}): Promise<void> => {
    await it.until(() => it.stage().deck.session(ID) !== undefined);
    serve(more.dir ?? DIR);
    it.stage().nav.open({ name: 'files', box: box(), of: ID, dir: DIR, ...more });
    await it.until(() => it.text('dialog').includes('notes.txt'));
  };
  const close = async (): Promise<void> => {
    it.stage().nav.close();
    await it.settle();
  };
  const at = (name: string, more: object = {}) =>
    ({ path: `${DIR}/${name}`, kind: 'file', root: DIR, ...more }) as const;
  const code = () => it.page().find('dialog section section');
  /** The sheet gives them to the file as a whole, which gives them on; here that takes an event. */
  const hasKeys = (): boolean => {
    const file = it.page().find('dialog [data-file]');
    if (document.activeElement === (file as never)) it.page().fire('dialog [data-file]', 'focus');
    return document.activeElement === (code() as never);
  };
  const shows = (name: string): boolean => code()?.textContent.startsWith(`${name} 1\n`) === true;
  type Row = ReturnType<ReturnType<Driver['page']>['all']>[number];
  /** Of a row its name, without the letters of its icon. */
  const nameOn = (row: Row | undefined): string =>
    (row?.children[1] as Row | undefined)?.textContent.trim() ?? '';
  const current = (): string | undefined =>
    nameOn(it.page().all('dialog [role="treeitem"][aria-selected="true"]').at(-1));
  const unfolded = (): readonly string[] =>
    it.page().all('dialog [role="treeitem"][aria-expanded="true"]').map(nameOn);
  const field = () => it.page().find('dialog input');
  const hits = (): readonly string[] =>
    it
      .page()
      .all('dialog [role="option"]')
      .map((each) => each.getAttribute('title') ?? '');
  const picked = (): string | undefined =>
    it.page().find('dialog [role="option"][aria-selected="true"]')?.getAttribute('title') ??
    undefined;
  const look = async (typed?: string): Promise<void> => {
    it.page().fire('dialog input', 'focus');
    await it.settle();
    if (typed !== undefined) await it.type('dialog input', typed);
  };

  afterEach(async () => {
    await close();
    tab.clear();
  });

  test('a path opens its file at its line, marked, and the tree down to it', async () => {
    await open({ at: at('src/app/long.ts', { line: 100 }) });
    await it.until(() => shows('src/app/long.ts') && current() === 'long.ts');
    expect(unfolded()).toEqual(['src', 'app']);
    expect(code()?.scrollTop).toBe(99 * 20);
    const marked = it.page().all('dialog pre [data-marked]');
    expect(marked.map((each) => each.getAttribute('data-n')?.split('\n')[0])).toEqual(['81']);
    expect(marked[0]?.style.getPropertyValue('--at')).toBe('19');
    // Its keys scroll it.
    expect(hasKeys()).toBe(true);
  });

  test('a line past the end is the last one, and a folder is unfolded with no file', async () => {
    await open({ at: at('notes.txt', { line: 9999 }) });
    await it.until(() => shows('notes.txt'));
    const [marked] = it.page().all('dialog pre [data-marked]');
    expect(marked?.getAttribute('data-n')?.split('\n').at(-1)).toBe('200');
    await close();
    await open({ at: at('src', { kind: 'dir', root: `${DIR}/src` }) });
    await it.until(() => it.button('main.ts') !== undefined);
    expect([unfolded(), code()]).toEqual([['src'], null]);
  });

  test('closed and opened again it is as it was left, also when the file is another by then', async () => {
    await open();
    await it.press('docs');
    await it.press('src');
    await it.until(() => it.button('main.ts') !== undefined);
    await it.press('main.ts');
    await it.until(() => shows('src/main.ts'));
    const view = code() as unknown as { scrollTop: number };
    view.scrollTop = 60 * 20;
    it.page().fire('dialog section section', 'scroll');
    const tree = it.page().find('dialog nav') as unknown as { scrollTop: number };
    tree.scrollTop = 90;
    it.page().fire('dialog nav', 'scroll');
    await close();
    // The old text stands there until the new one has come.
    const { promise, resolve } = Promise.withResolvers<void>();
    await it.until(() => it.stage().deck.session(ID) !== undefined);
    it.stage().nav.open({ name: 'files', box: box(), of: ID, dir: DIR });
    it.stage().answer('files.read', async () => {
      await promise;
      return { text: text('by the agent'), stamp: 'new' };
    });
    await it.until(() => shows('src/main.ts'));
    expect([current(), unfolded(), code()?.scrollTop]).toEqual(['main.ts', ['docs', 'src'], 1200]);
    expect(it.page().find('dialog nav')?.scrollTop).toBe(90);
    resolve();
    await it.until(() => shows('by the agent'));
    expect(code()?.scrollTop).toBe(1200);
  });

  test('each terminal has its own, and a path that is pressed goes before what was left', async () => {
    await open();
    await it.press('notes.txt');
    await it.until(() => shows('notes.txt'));
    await close();
    await open({ of: 'home/8' });
    expect(code()).toBeNull();
    await close();
    await open({ at: at('src/main.ts', { line: 3 }) });
    await it.until(() => shows('src/main.ts'));
    await close();
    await open();
    await it.until(() => shows('src/main.ts'));
    // The one before it is still known: it is the first that is offered.
    await look();
    expect(hits()).toEqual(['notes.txt', 'docs/web.md']);
  });

  test('a file that is gone by then says so in its place, beside the tree', async () => {
    await open({ at: at('src/main.ts') });
    await it.until(() => shows('src/main.ts'));
    await close();
    it.stage().nav.open({ name: 'files', box: box(), of: ID, dir: DIR });
    it.stage().answer('files.read', () => {
      throw it.stage().refuse({ code: 'not_found', message: 'It is not there any more.' });
    });
    await it.until(() => it.text('dialog').includes('It is not there any more.'));
    expect(code()).toBeNull();
    expect(it.button('notes.txt')).toBeDefined();
  });

  test('back to the tree it stays there, and the folder above keeps what is unfolded', async () => {
    await open({ at: at('src/main.ts') });
    await it.until(() => shows('src/main.ts'));
    const back = it.page().all('dialog section header button')[0];
    it.page().fire(back as never, 'click');
    await it.settle();
    expect(code()).toBeNull();
    await it.press('Parent folder');
    await it.until(() =>
      it.asked('files.list').some((each) => (each as { dir: string }).dir === '/home/me'),
    );
    await close();
    await open();
    expect(code()).toBeNull();
    // It is in no repository: the last folders say where it is.
    expect(it.text('dialog nav')).toContain('home/me');
  });

  test('a part of a name and Enter: the file is there, the list is gone and the tree shows where', async () => {
    await open({ find: true });
    await look('lin');
    await it.until(() => hits().length === 2);
    expect([hits(), picked()]).toEqual([
      ['src/app/link.ts', 'src/app/link-sheet.ts'],
      'src/app/link.ts',
    ]);
    const [first] = it.page().all('dialog [role="option"]');
    // Its name, the letters in it that were typed, and its folder.
    expect(first?.textContent).toContain('link.ts');
    expect(first?.querySelector('span > span')?.textContent).toBe('lin');
    expect(await it.key('dialog input', 'ArrowDown')).toBe(true);
    expect(picked()).toBe('src/app/link-sheet.ts');
    await it.key('dialog input', 'Enter');
    await it.until(() => shows('src/app/link-sheet.ts'));
    expect([hits(), unfolded(), current()]).toEqual([[], ['src', 'app'], 'link-sheet.ts']);
    expect(hasKeys()).toBe(true);
    // Looked for again, the last words are there, to be sent once more or typed over.
    await look();
    expect([field()?.value, hits()[0]]).toEqual(['lin', 'src/app/link.ts']);
  });

  test('the keys of the list, and Escape closes it before the window', async () => {
    await open();
    await look('');
    const all = [...hits()];
    expect(all).toEqual(['docs/web.md']);
    await it.type('dialog input', 's');
    await it.until(() => hits().length > 2);
    const count = hits().length;
    await it.key('dialog input', 'ArrowUp');
    expect(picked()).toBe(hits()[count - 1]);
    await it.key('dialog input', 'PageUp');
    expect(picked()).toBe(hits()[0]);
    await it.key('dialog input', 'PageDown');
    expect(picked()).toBe(hits()[Math.min(8, count - 1)]);
    expect(await it.key('dialog input', 'Escape')).toBe(true);
    expect(hits()).toEqual([]);
    expect(field()?.getAttribute('aria-expanded')).toBe('false');
    // The next one is the window's.
    expect(await it.key('dialog input', 'Escape')).toBe(false);
    await it.key('dialog input', 'ArrowDown');
    expect(hits()).toHaveLength(count);
    it.page().fire('dialog input', 'blur');
    await it.settle();
    expect([hits(), field()?.value]).toEqual([[], '']);
  });

  test('a line behind the name, a row that is pressed, and what is gone is not offered', async () => {
    await open({ find: true });
    await look('main:42');
    await it.until(() => hits().length === 1);
    it.page().fire('dialog [role="option"]', 'click');
    await it.until(() => shows('src/main.ts'));
    expect(code()?.scrollTop).toBe(41 * 20);
    // The same file again, at another line.
    await look(`${DIR}/src/main.ts:80: error`);
    await it.key('dialog input', 'Enter');
    expect(code()?.scrollTop).toBe(79 * 20);
    await look('old');
    expect(hits()).toEqual([]);
    expect(it.text('dialog [role="listbox"]')).toBe('No file is called that');
    // Nothing to open: Enter leaves it as it is.
    await it.key('dialog input', 'Enter');
    expect(it.text('dialog [role="listbox"]')).toBe('No file is called that');
  });

  test('a line alone is one of the file that is open', async () => {
    await open({ at: at('src/app/long.ts') });
    await it.until(() => shows('src/app/long.ts'));
    await look(':100');
    expect(hits()).toEqual(['src/app/long.ts']);
    await it.key('dialog input', 'Enter');
    await it.until(() => it.page().all('dialog pre [data-marked]').length === 1);
    expect(code()?.scrollTop).toBe(99 * 20);
    await close();
    // With none open there is nothing it could be of.
    tab.clear();
    await open();
    await look(':100');
    expect(hits()).toEqual([]);
  });

  test('a file that is gone hides none that fit less well', async () => {
    const dir = '/home/me/store';
    await open({ dir });
    const path = `${dir}/store.ts`;
    it.stage().answer('files.changed', () => ({
      files: [{ path, name: 'store.ts', state: 'gone' }],
      more: false,
    }));
    it.stage().answer('files.names', () => ({
      names: ['store.ts', 'store/index.ts'],
      more: false,
    }));
    await close();
    it.stage().nav.open({ name: 'files', box: box(), of: ID, dir });
    await it.until(() => it.text('dialog').includes('store.ts'));
    await look('store');
    await it.until(() => hits().length > 0);
    expect(hits()).toEqual(['store/index.ts']);
  });

  test('the names are read when somebody looks for one: once a window, and not to look at files', async () => {
    const dir = '/home/me/fresh';
    const reads = (): number =>
      it.asked('files.names').filter((each) => (each as { dir: string }).dir === dir).length;
    await open({ dir });
    expect(reads()).toBe(0);
    const { promise, resolve } = Promise.withResolvers<void>();
    it.stage().answer('files.names', async () => {
      await promise;
      return { names: NAMES, more: false };
    });
    await look('web');
    // On their way: what git sees changed is found, and nothing says that there is no such file.
    expect(it.text('dialog [role="listbox"]')).toBe('');
    resolve();
    await it.until(() => hits().includes('docs/web.md'));
    await look('main');
    expect(reads()).toBe(1);
    await close();
    await open({ dir });
    expect(reads()).toBe(1);
    // Those of the last time are there at once.
    await look('main');
    expect([hits(), reads()]).toEqual([['src/main.ts'], 2]);
  });

  test('after a reload it is as it was left, not as it was opened', async () => {
    type Sheet = Parameters<Nav['open']>[0];
    /** The page is gone without a word, and comes back with what the browser has kept. */
    const reload = async (): Promise<void> => {
      const { deck } = it.stage().history.state as { deck: { sheet: Sheet } };
      const kept = new Map(tab);
      await close();
      tab.clear();
      for (const [key, value] of kept) tab.set(key, value);
      it.stage().nav.open(deck.sheet);
      await it.until(() => it.text('dialog').includes('notes.txt'));
    };
    await open({ at: at('src/main.ts', { line: 3 }) });
    await it.until(() => shows('src/main.ts'));
    await reload();
    await it.until(() => shows('src/main.ts'));
    await it.press('notes.txt');
    await it.until(() => shows('notes.txt'));
    await reload();
    await it.until(() => shows('notes.txt'));
    expect(unfolded()).toEqual(['src']);
  });

  test('a relay that does not know the names says so, and what somebody has seen is found', async () => {
    const dir = '/home/me/old';
    await open({ dir, at: { path: `${dir}/src/main.ts`, kind: 'file', root: dir } });
    await it.press('notes.txt');
    it.stage().answer('files.names', () => {
      throw it.stage().refuse({ code: 'invalid', message: 'The relay does not know this.' });
    });
    await look('mai');
    await it.until(() => hits().length === 1);
    expect(hits()).toEqual(['src/main.ts']);
    await it.type('dialog input', 'zzz');
    await it.until(() => it.text('dialog [role="listbox"]') !== '');
    expect(it.text('dialog [role="listbox"]')).toBe(
      'This relay is older than the page and cannot list names. Update it.',
    );
  });

  test('with nothing open the pane names the keys that lead on', async () => {
    await open();
    const can = it
      .page()
      .all('dialog dl > div')
      .map((row) => row.textContent);
    expect(can).toEqual([
      ...['Go to fileCtrl P', 'Search in all filesCtrl Shift F', 'New fileAlt N'],
      ...['ChangesCtrl Shift G', 'CloseEsc'],
    ]);
    await close();
  });

  test('? shows every key over the window, which is as it was once that is closed', async () => {
    await open();
    const press = async (key: string, on?: unknown): Promise<boolean> => {
      const none = { altKey: false, ctrlKey: false, metaKey: false, shiftKey: true, code: '' };
      const event = Object.assign(new Event('keydown', { cancelable: true }), { key, ...none });
      (on as { focus?(): void } | undefined)?.focus?.();
      // As it comes from there: the window alone hears it here.
      Object.defineProperty(event, 'target', { value: on });
      dispatchEvent(event);
      await it.settle();
      return event.defaultPrevented;
    };
    const sheets = () => it.page().all('dialog');
    // In a field it is a letter.
    expect(await press('?', it.page().find('dialog input'))).toBe(false);
    expect(sheets()).toHaveLength(1);
    (document.activeElement as HTMLElement | null)?.blur?.();
    expect(await press('?', it.page().find('dialog [role="treeitem"]'))).toBe(true);
    await it.until(() => sheets().length === 2);
    const shown = (sheets().at(-1)?.querySelectorAll('dd') ?? []).length;
    expect(shown).toBeGreaterThan(20);
    // Those of this window first.
    const titles = [...(sheets().at(-1)?.querySelectorAll('h3') ?? [])].map(
      (one) => one.textContent,
    );
    expect(titles).toEqual([
      'In the files window',
      'Everywhere',
      'Panes, also from inside a terminal',
    ]);
    const keys = new Set(
      [...(sheets().at(-1)?.querySelectorAll('dd > *') ?? [])].map((key) => key.textContent),
    );
    // Those of the field of the search stand on its own buttons.
    const { nextMatch: _, previousMatch: __, startAgain: ___, ...all } = KEYS;
    const named = Object.values(all).flatMap((combos) =>
      combos.map((combo) => keyNames(combo, false)),
    );
    expect([...new Set(named)].filter((name) => !keys.has(name))).toEqual([]);
    it.page().fire(sheets().at(-1)?.querySelector('button') as never, 'click');
    await it.until(() => sheets().length === 1);
    expect(it.page().all('dialog [role="treeitem"]').length).toBeGreaterThan(2);
    await close();
  });

  test('Alt+Shift+O takes the keys to the field: over a file, and from the terminal', async () => {
    const press = async (): Promise<boolean> => {
      const keys = { key: 'O', code: 'KeyO', altKey: true, shiftKey: true, ctrlKey: false };
      const event = new Event('keydown', { cancelable: true });
      dispatchEvent(Object.assign(event, { ...keys, metaKey: false }));
      await it.settle();
      return event.defaultPrevented;
    };
    await open({ at: at('src/main.ts') });
    await it.until(() => shows('src/main.ts'));
    expect(hasKeys()).toBe(true);
    expect(await press()).toBe(true);
    expect(document.activeElement).toBe(field() as never);
    await close();
    // The page of the terminal hears them, once it is drawn.
    await it.until(() => it.button('Files') !== undefined);
    expect(await press()).toBe(true);
    const { dir = '' } = it.stage().deck.session(ID) ?? {};
    const sheet = it.stage().nav.sheet();
    expect(sheet).toEqual({ name: 'files', box: box(), of: ID, dir, find: true });
    await it.until(() => field() !== null);
    expect(document.activeElement).toBe(field() as never);
  });
};

describeStage('shells', windows, { globals });
