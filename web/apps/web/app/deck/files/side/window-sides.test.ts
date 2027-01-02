// What stands around the file that is read: the ones that are open over it, and beside it the tree,
// what is changed, or the lines somebody looks for.
import { afterEach, expect, test } from '@ultimat3/testing';
import { type Server, serve } from '../../../../test/files-server';
import { type Driver, describeStage } from '../../../../test/stage';

const tab = new Map<string, string>();
const globals = {
  sessionStorage: {
    getItem: (key: string) => tab.get(key) ?? null,
    setItem: (key: string, value: string) => void tab.set(key, value),
  },
  getComputedStyle: () => ({ fontSize: '16px', lineHeight: '20px', getPropertyValue: () => '' }),
  // A key that the window hands on to the file.
  KeyboardEvent: class extends Event {
    constructor(type: string, { bubbles, cancelable, ...keys }: KeyboardEventInit = {}) {
      super(type, { bubbles: bubbles === true, cancelable: cancelable === true });
      Object.assign(this, keys);
    }
  },
};

const FILES = {
  'src/a.ts': 'const total = 1;\nconst other = 2;',
  'src/b.ts': '  return total;',
  'src/index.ts': 'one',
  'index.ts': 'two',
  'notes.txt': 'the total of it',
};

const within = (one: Node | null, other: unknown): boolean => {
  for (let up = one; up !== null; up = up.parentNode) if (up === other) return true;
  return false;
};

const sides = (it: Driver): void => {
  const ID = 'home/9';
  let server: Server;
  let count = 0;
  type Element = ReturnType<ReturnType<Driver['page']>['all']>[number];
  const all = (selector: string): readonly Element[] => it.page().all(selector);
  const text = (one: Element | undefined): string => one?.textContent.trim() ?? '';
  /** `a.ts*` is kept, `<a.ts>` is in front. */
  /** The others are the three ways beside it. */
  const isOfFile = (tab: Element): boolean => tab.getAttribute('title')?.startsWith('/') === true;
  const tabs = (): readonly string[] =>
    all('dialog [title][role="tab"]').flatMap((one) => {
      if (!isOfFile(one)) return [];
      const name = `${(one.getAttribute('title') ?? '').split('\n')[0]?.slice(server.root.length + 1)}`;
      const isKept = (one.parentNode as Element).getAttribute('data-kept') === 'true';
      const said = `${name}${isKept ? '*' : ''}`;
      return one.getAttribute('aria-selected') === 'true' ? `<${said}>` : said;
    });
  const tabOf = (name: string): Element => {
    const found = all('dialog [title][role="tab"]').find((one) =>
      one.getAttribute('title')?.startsWith(`${server.root}/${name}`),
    );
    if (found === undefined) expect.unreachable(`no tab for ${name} in ${tabs()}`);
    return found;
  };
  const fire = async (on: Element | string, type: string, event: object = {}): Promise<void> => {
    it.page().fire(on as never, type, {
      ...{ preventDefault: () => undefined, stopPropagation: () => undefined },
      ...{ currentTarget: on, target: on },
      ...event,
    });
    await it.settle();
  };
  /** A key of the window, wherever the keys are. */
  const press = async (code: string, more: object): Promise<boolean> => {
    const keys = { altKey: false, ctrlKey: false, metaKey: false, shiftKey: false };
    const event = new Event('keydown', { cancelable: true });
    const key = code.replace('Key', '').toLowerCase();
    dispatchEvent(Object.assign(event, { key, code, ...keys, ...more }));
    await it.settle();
    return event.defaultPrevented;
  };
  const ways = (): readonly (readonly [string, boolean])[] =>
    all('dialog [role="tab"]')
      .filter((one) => !isOfFile(one))
      .map((one) => [text(one), one.getAttribute('aria-selected') === 'true']);
  const side = (): string | undefined => ways().find(([, isOn]) => isOn)?.[0];
  const window_ = (): Element | undefined =>
    all('dialog [style]').find((one) => Boolean(one.style.getPropertyValue('--side')));
  const sought = () => it.page().find('dialog input[data-keys]') as unknown as HTMLInputElement;
  const lines = (): readonly string[] =>
    all('dialog [role="option"]').map((one) => text(one.children[1] as Element));
  const picked = (): string =>
    text(all('dialog [role="option"][aria-selected="true"]')[0]?.children[1] as never);
  type Files = Extract<
    ReturnType<ReturnType<Driver['stage']>['nav']['sheet']>,
    { readonly name: 'files' }
  >;
  const reopen = async (more: Partial<Files> = {}): Promise<void> => {
    it.stage().nav.close();
    await it.settle();
    const box = it.stage().deck.session(ID)?.box ?? '';
    it.stage().nav.open({ name: 'files', box, of: ID, dir: server.root, ...more });
    await it.until(() => all('dialog [role="tab"]').length > 0);
  };
  const open = async (change?: (files: Map<string, string>) => void): Promise<void> => {
    await it.until(() => it.stage().deck.session(ID) !== undefined);
    count += 1;
    server = serve(it, `/home/me/side-${count}`, FILES);
    change?.(server.files);
    await reopen();
    await it.until(() => it.button('notes.txt') !== undefined);
  };
  const shows = async (name: string): Promise<void> =>
    it.until(
      () =>
        it.page().find('dialog [data-file]')?.getAttribute('aria-label') ===
        `${server.root}/${name}`,
    );
  afterEach(async () => {
    it.stage().nav.close();
    await it.settle();
    tab.clear();
    it.kept.delete('lol.files.side');
  });

  test('a file that is only looked at makes room for the next, and a second press keeps it', async () => {
    await open();
    await it.press('src');
    await it.until(() => it.button('b.ts') !== undefined);
    await it.press('notes.txt');
    expect(tabs()).toEqual(['<notes.txt>']);
    await it.press('a.ts');
    expect(tabs()).toEqual(['<src/a.ts>']);
    await fire(tabOf('src/a.ts'), 'dblclick');
    await it.press('b.ts');
    expect(tabs()).toEqual(['src/a.ts*', '<src/b.ts>']);
    // Typed in, it stays by itself, and a dot says that it is not saved.
    await it.until(() => it.button('Edit') !== undefined);
    await it.press('Edit');
    await it.type('dialog textarea', 'mine');
    await it.until(() => tabs()[1] === '<src/b.ts*>');
    expect((tabOf('src/b.ts').parentNode as Element).getAttribute('data-unsaved')).toBe('true');
    // A list of tabs holds them and not their crosses, and the file is called by its own.
    const [list] = all('dialog [role="tablist"][aria-owns]');
    const ids = all('dialog [role="tab"]')
      .filter(isOfFile)
      .map((one) => one.getAttribute('id'));
    expect([list?.getAttribute('aria-owns'), list?.children.length]).toEqual([ids.join(' '), 0]);
    expect(it.page().find(`dialog [aria-labelledby="${ids[1]}"] [data-file]`) === null).toBe(false);
    // The arrows walk them, and the browser's middle button closes.
    await fire(tabOf('src/b.ts'), 'keydown', { key: 'ArrowLeft' });
    expect(tabs()).toEqual(['<src/a.ts*>', 'src/b.ts*']);
    await fire(tabOf('src/b.ts'), 'auxclick', { button: 1 });
    expect(tabs()).toEqual(['<src/a.ts*>']);
    // What was typed in it is not lost: it is reached from the tree.
    expect(it.text('dialog nav')).toContain('Not saved');
    await it.press('src/b.ts');
    expect(tabs()).toEqual(['src/a.ts*', '<src/b.ts*>']);
    // While somebody types a Mac has a sign of its own there.
    (it.page().find('dialog textarea') as unknown as HTMLElement).focus();
    expect(await press('KeyW', { altKey: true, key: '∑' })).toBe(false);
    expect(tabs()).toEqual(['src/a.ts*', '<src/b.ts*>']);
    expect(await press('KeyW', { altKey: true })).toBe(true);
    expect(tabs()).toEqual(['<src/a.ts*>']);
    await it.press('Close a.ts');
    expect([tabs(), it.text('dialog')]).toEqual([[], expect.stringContaining('Pick a file')]);
    // With none in front the key is not ours.
    expect(await press('KeyW', { altKey: true })).toBe(false);
    await fire(it.button('b.ts') as Element, 'click');
    await fire(tabOf('src/b.ts'), 'keydown', { key: 'Delete' });
    expect(tabs()).toEqual([]);
  });

  test('what is closed gives the keys to the tab that comes to the front, the last one to the tree', async () => {
    await open();
    await it.press('src');
    await it.until(() => it.button('index.ts') !== undefined);
    for (const name of ['notes.txt', 'a.ts']) {
      await it.press(name);
      await fire(tabOf(name === 'a.ts' ? 'src/a.ts' : name), 'dblclick');
    }
    await it.press('index.ts');
    expect(tabs()).toEqual(['notes.txt*', 'src/a.ts*', '<src/index.ts>']);
    const keys = (): string | null =>
      (document.activeElement as Element | null)?.getAttribute('title') ?? null;
    (tabOf('src/index.ts') as unknown as HTMLElement).focus();
    await fire(tabOf('src/index.ts'), 'keydown', { key: 'Delete' });
    expect([tabs(), keys()]).toEqual([['notes.txt*', '<src/a.ts*>'], `${server.root}/src/a.ts`]);
    // Whoever reads the file goes on with the next one.
    const text_ = () => it.page().find('dialog section section') as unknown as HTMLElement | null;
    await it.until(() => text_() !== null);
    text_()?.focus();
    expect(await press('KeyW', { altKey: true })).toBe(true);
    await shows('notes.txt');
    await it.until(() => document.activeElement === (text_() as never));
    (tabOf('notes.txt') as unknown as HTMLElement).focus();
    await fire(tabOf('notes.txt'), 'keydown', { key: 'Delete' });
    expect(tabs()).toEqual([]);
    expect(document.activeElement).toBe(it.page().find('dialog nav[data-keys]') as never);
  });

  test('beside its tab, which has a dot, what is not saved is not listed once more', async () => {
    it.media.add('(min-width: 48rem)');
    await open();
    await it.press('notes.txt');
    await it.until(() => it.button('Edit') !== undefined);
    await it.press('Edit');
    await it.type('dialog textarea', 'mine');
    await it.until(() => tabs()[0] === '<notes.txt*>');
    const listed = () => all('dialog nav ul button').map((one) => one.getAttribute('title'));
    expect(listed()).not.toContain(`${server.root}/notes.txt`);
    await fire(tabOf('notes.txt'), 'auxclick', { button: 1 });
    expect(listed()).toContain(`${server.root}/notes.txt`);
    it.media.clear();
  });

  test('two files with one name have their folders beside it, and the tabs are there again', async () => {
    await open();
    await it.press('src');
    await it.until(() => all('dialog [role="treeitem"]').length > 4);
    const rows = all('dialog [role="treeitem"]').filter((one) => text(one).endsWith('index.ts'));
    for (const row of rows) await fire(row, 'dblclick');
    expect(
      all('dialog [role="tab"]')
        .filter(isOfFile)
        .map((one) => text(one).replace(/^TS/, '')),
    ).toEqual(['index.ts src', `index.ts side-${count}`]);
    const before = tabs();
    await reopen();
    expect(tabs()).toEqual(before);
  });

  test('the side is hidden and as wide as somebody wants it, at the next visit too', async () => {
    await open();
    const isHidden = () => window_()?.getAttribute('data-hidden') === 'true';
    expect([isHidden(), window_()?.style.getPropertyValue('--side')]).toEqual([false, '20rem']);
    await fire('dialog [role="separator"]', 'keydown', { key: 'ArrowRight' });
    expect(window_()?.style.getPropertyValue('--side')).toBe('21rem');
    expect(await press('KeyB', { ctrlKey: true })).toBe(true);
    expect(isHidden()).toBe(true);
    await reopen();
    expect([isHidden(), window_()?.style.getPropertyValue('--side')]).toEqual([true, '21rem']);
    await it.press('Show the file list');
    expect(isHidden()).toBe(false);
    await fire('dialog [role="separator"]', 'dblclick');
    expect(window_()?.style.getPropertyValue('--side')).toBe('20rem');
    await it.press('Hide the file list');
    expect(isHidden()).toBe(true);
    // To look for a file by its name the field comes back alone.
    expect(await press('KeyP', { ctrlKey: true })).toBe(true);
    expect([isHidden(), window_()?.getAttribute('data-find')]).toEqual([true, 'true']);
    expect((document.activeElement as Element | null)?.getAttribute('aria-label')).toBe(
      'Go to file',
    );
  });

  test('what is changed stands in a list with its count, and a press shows what is not as it was', async () => {
    await open((files) => {
      files.set('src/a.ts', 'const total = 3;');
      files.set('src/new.ts', 'new');
    });
    await it.until(() => ways()[1]?.[0] === 'Changes2');
    await fire(
      all('dialog [role="tab"]').find((one) => text(one) === 'Files') as Element,
      'keydown',
      {
        key: 'ArrowRight',
      },
    );
    expect(side()).toBe('Changes2');
    await it.until(() => all('dialog [data-row]').length === 2);
    expect(it.text('dialog [role="tabpanel"]')).toContain('main');
    await fire(all('dialog [data-row]')[0] as Element, 'click');
    await shows('src/a.ts');
    expect(tabs()).toEqual(['<src/a.ts>']);
    expect(it.asked('files.before').at(-1)).toMatchObject({ path: `${server.root}/src/a.ts` });
    // As it was left, and at what somebody asks for.
    await reopen();
    expect(side()).toBe('Changes2');
    const at = { path: `${server.root}/notes.txt`, kind: 'file', root: server.root } as const;
    await reopen({ at });
    expect(side()).toBe('Files');
    await reopen({ side: 'changes' });
    expect(side()).toBe('Changes2');
    await reopen({ side: 'search' });
    expect([side(), document.activeElement === (sought() as never)]).toEqual(['Search', true]);
  });

  test('behind the last change of a file comes the next file, and before the first the one before', async () => {
    await open((files) => {
      files.set('src/a.ts', 'const total = 3;');
      files.set('src/b.ts', 'return 1;');
    });
    await reopen({ side: 'changes' });
    await it.until(() => all('dialog [data-row]').length === 2);
    await fire(all('dialog [data-row]')[0] as Element, 'click');
    await shows('src/a.ts');
    const step = async (name: string): Promise<void> => {
      await it.until(() => it.button(name) !== undefined);
      await it.press(name);
    };
    await step('Next change');
    await step('Next change');
    await shows('src/b.ts');
    expect(tabs()).toEqual(['<src/b.ts>']);
    await step('Next change');
    // Behind the last file there is none.
    await step('Next change');
    await shows('src/b.ts');
    await step('Previous change');
    await step('Previous change');
    await shows('src/a.ts');
  });

  test('F7 in the list goes to the first change, and on from the file that is open', async () => {
    await open((files) => {
      files.set('src/a.ts', 'const total = 3;');
      files.set('src/b.ts', 'return 1;');
    });
    await reopen({ side: 'changes' });
    await it.until(() => all('dialog [data-row]').length === 2);
    const isIn = (): boolean => {
      const file = it.page().find('dialog [data-file]');
      return file !== null && within(document.activeElement as never, file);
    };
    expect(await press('F7', { key: 'F7' })).toBe(true);
    await shows('src/a.ts');
    await it.until(() => it.button('Next change') !== undefined);
    // Back in the list: the file gets the keys, and this one.
    (all('dialog [data-row]')[1] as unknown as HTMLElement).focus();
    const heard: string[] = [];
    const file = it.page().find('dialog [data-file]') as unknown as HTMLElement;
    // It goes on to another change in it, and says so.
    file.dispatchEvent = (event) => heard.push((event as KeyboardEvent).key) === 0;
    expect(await press('F7', { key: 'F7' })).toBe(true);
    expect([isIn(), heard, tabs()]).toEqual([true, ['F7'], ['<src/a.ts>']]);
  });

  test('where the file lies over the list, the arrows walk the list alone', async () => {
    await open();
    await reopen({ side: 'search' });
    await it.type('dialog input[data-keys]', 'total');
    await it.until(() => lines().length === 3);
    const isOpen = () => window_()?.getAttribute('data-open') === 'true';
    await fire('dialog input[data-keys]', 'keydown', { key: 'ArrowDown' });
    await fire('dialog input[data-keys]', 'keydown', { key: 'ArrowDown' });
    expect([picked(), isOpen(), tabs()]).toEqual(['return total;', false, []]);
    expect(document.activeElement === (sought() as never)).toBe(true);
    await fire('dialog input[data-keys]', 'keydown', { key: 'Enter' });
    await shows('src/b.ts');
    expect([isOpen(), document.activeElement === (sought() as never)]).toEqual([true, false]);
    // A finger on a line means that one.
    await reopen({ side: 'search' });
    await it.until(() => lines().length === 3);
    await fire(all('dialog [role="option"]')[2] as Element, 'click');
    await shows('notes.txt');
    expect(isOpen()).toBe(true);
  });

  test('Enter before the lines are here opens none of what was looked for before', async () => {
    it.media.add('(min-width: 48rem)');
    await open();
    await reopen({ side: 'search' });
    await it.type('dialog input[data-keys]', 'total');
    await it.until(() => lines().length === 3);
    const late = Promise.withResolvers<void>();
    it.stage().answer('files.search', async () => {
      await late.promise;
      return { lines: [{ name: 'notes.txt', line: 1, text: 'other', at: [] }], more: false };
    });
    await it.type('dialog input[data-keys]', 'other');
    const asked = it.asked('files.search').length;
    await fire('dialog input[data-keys]', 'keydown', { key: 'Enter' });
    await fire('dialog input[data-keys]', 'keydown', { key: 'ArrowDown' });
    expect([tabs(), picked()]).toEqual([[], '']);
    // It does not wait for a pause then.
    await it.until(() => it.asked('files.search').length === asked + 1);
    late.resolve();
    await it.until(() => lines().length === 1);
    await fire('dialog input[data-keys]', 'keydown', { key: 'Enter' });
    await shows('notes.txt');
    it.media.clear();
  });

  test('a search that found nothing in its time is not said to have looked at all of it', async () => {
    await open();
    await reopen({ side: 'search' });
    it.stage().answer('files.search', () => ({ lines: [], more: true }));
    await it.type('dialog input[data-keys]', 'total');
    await it.until(() => it.text('dialog [role="status"]').includes('took too long'));
    expect(it.text('dialog [role="status"]')).not.toContain('No line matches');
  });

  test('the lines that have a word are walked with the arrows, and Enter goes into the file', async () => {
    it.media.add('(min-width: 48rem)');
    await open();
    expect(await press('KeyF', { ctrlKey: true, shiftKey: true })).toBe(true);
    await it.until(() => sought() !== null);
    expect([side(), document.activeElement === (sought() as never)]).toEqual(['Search', true]);
    const ask = async (words: string): Promise<void> => {
      await it.type('dialog input[data-keys]', words);
      await it.until(() =>
        it.asked('files.search').some((each) => (each as { text: string }).text === words),
      );
      await it.settle();
    };
    await ask('total');
    await it.until(() => lines().length === 3);
    expect(lines()).toEqual(['const total = 1;', 'return total;', 'the total of it']);
    expect(it.text('dialog [role="status"]')).toBe('3 lines in 3 files');
    expect(all('dialog mark').map(text)).toEqual(['total', 'total', 'total']);
    // A row has room for a part of a long line; all of it is a rest of the pointer away.
    const whole = all('dialog [role="option"]').map((one) => one.getAttribute('title') ?? '');
    expect(lines()).toEqual(whole);
    expect(picked()).toBe('');
    await fire('dialog input[data-keys]', 'keydown', { key: 'ArrowDown' });
    await shows('src/a.ts');
    expect([picked(), document.activeElement === (sought() as never)]).toEqual([
      'const total = 1;',
      true,
    ]);
    await fire('dialog input[data-keys]', 'keydown', { key: 'ArrowDown' });
    await shows('src/b.ts');
    expect(tabs()).toEqual(['<src/b.ts>']);
    await fire('dialog input[data-keys]', 'keydown', { key: 'PageDown' });
    await shows('notes.txt');
    await fire('dialog input[data-keys]', 'keydown', { key: 'ArrowUp' });
    await shows('src/b.ts');
    await fire('dialog input[data-keys]', 'keydown', { key: 'Enter' });
    await it.until(() => document.activeElement !== (sought() as never));
    // By hand.
    await fire(all('dialog [role="option"]')[2] as Element, 'click');
    await shows('notes.txt');
    expect(picked()).toBe('the total of it');
    await it.press('Match case');
    expect(it.button('Match case')?.getAttribute('aria-pressed')).toBe('true');
    await it.until(() => (it.asked('files.search').at(-1) as { isCase: boolean }).isCase);
    await ask('nothing');
    await it.until(() => it.text('dialog [role="status"]') === 'No line matches');
    await fire('dialog input[data-keys]', 'keydown', { key: 'Enter' });
    await fire('dialog input[data-keys]', 'keydown', { key: 'ArrowDown' });
    await shows('notes.txt');
    it.stage().answer('files.search', () => ({
      ...{ lines: [{ name: 'notes.txt', line: 1, text: 'x', at: [] }], more: true },
    }));
    await ask('x');
    await it.until(() => it.text('dialog [role="status"]').startsWith('These are the first'));
    it.media.clear();
  });

  test('what was found stands further down in a text with new lines on top', async () => {
    await open();
    await it.press('src');
    await it.until(() => it.button('a.ts') !== undefined);
    await it.press('a.ts');
    await shows('src/a.ts');
    await it.press('Edit');
    await it.type('dialog textarea', `// 1\n// 2\n${FILES['src/a.ts']}`);
    await press('KeyF', { ctrlKey: true, shiftKey: true });
    await it.type('dialog input[data-keys]', 'other');
    await it.until(() => lines().length === 1);
    await fire(all('dialog [role="option"]')[0] as Element, 'click');
    const [marked] = all('dialog pre [data-marked]');
    const at = Number(marked?.style.getPropertyValue('--at'));
    expect(marked?.textContent.split('\n')[at]).toBe('const other = 2;');
    await it.type('dialog textarea', FILES['src/a.ts']);
  });

  test('an older relay cannot search, and what is no pattern is said in the server’s words', async () => {
    await open();
    server.refuse('files.search', 'invalid');
    await reopen({ side: 'search' });
    await it.type('dialog input[data-keys]', 'zz(');
    await it.until(() => it.text('dialog [role="status"]') !== '');
    expect(it.text('dialog [role="status"]')).toBe(
      'This relay is older than the page and cannot do this yet. Update it.',
    );
    await it.press('Regular expression');
    await it.until(() => it.text('dialog [role="status"]') === 'files.search was refused.');
  });
};

describeStage('shells', sides, { globals });
