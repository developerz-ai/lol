// Two keys that are for the open file wherever in the window they are pressed: Ctrl+S saves it, and F7
// goes from change to change and on to the next file, whatever kind of file is on the way.
import { afterEach, expect, test } from '@ultimat3/testing';
import { MAX_FILE_BYTES } from '@web/protocol';
import { type Server, serve } from '../../../test/files-server';
import { type Driver, describeStage } from '../../../test/stage';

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
      Object.assign(this, { altKey: false, ctrlKey: false, metaKey: false, shiftKey: false }, keys);
    }
  },
};

type Element = ReturnType<ReturnType<Driver['page']>['all']>[number];

const FILES = {
  'a.ts': 'one\ntwo\nthree\nfour\n',
  'b.png': 'a picture',
  'd.md': 'a document\n',
  'f-large.ts': 'small\n',
  'g.ts': 'last\n',
  'z-same.ts': 'nobody has changed it\n',
};
/** In the order of the list. */
const CHANGED = ['a.ts', 'b.png', 'c-empty.ts', 'd.md', 'e-renamed.ts', 'f-large.ts', 'g.ts'];

const anywhere = (it: Driver): void => {
  const ID = 'home/9';
  let server: Server;
  let count = 0;
  const all = (selector: string): readonly Element[] => it.page().all(selector);
  const find = (selector: string): Element | null => it.page().find(selector);
  /** A page of a test has no way to send an event to one of its elements: the window hears it first. */
  const sends = (): void => {
    const made = Object.getPrototypeOf(find('dialog')) as Record<string, unknown>;
    made.dispatchEvent ??= function (this: Element, event: Event): boolean {
      Object.defineProperty(event, 'target', { value: this, configurable: true });
      let isStopped = false;
      event.stopPropagation = () => {
        isStopped = true;
      };
      dispatchEvent(event);
      const own = this as unknown as {
        listenerFor(name: string): ((event: Event) => void) | undefined;
      };
      if (!isStopped) own.listenerFor(event.type)?.(event);
      return !event.defaultPrevented;
    };
  };
  const open = async (change: (files: Map<string, string>) => void, side: string) => {
    await it.until(() => it.stage().deck.session(ID) !== undefined);
    count += 1;
    server = serve(it, `/home/me/anywhere-${count}`, FILES);
    change(server.files);
    const box = it.stage().deck.session(ID)?.box ?? '';
    it.stage().nav.open({
      ...{ name: 'files', box, of: ID, dir: server.root },
      side: side as 'tree' | 'changes',
    });
    await it.until(() => it.button('a.ts') !== undefined || all('dialog [data-row]').length > 0);
    sends();
  };
  const front = (): string =>
    find('dialog [data-file]')
      ?.getAttribute('aria-label')
      ?.slice(server.root.length + 1) ?? '';
  const field = () => find('dialog textarea') as unknown as { value: string } | null;
  /** A key as the browser has it first, with the keys on this element. Whether it is the page's. */
  const press = async (key: string, more: object, on?: Element | null): Promise<boolean> => {
    const none = { altKey: false, ctrlKey: false, metaKey: false, shiftKey: false, code: '' };
    const event = Object.assign(new Event('keydown', { cancelable: true }), { key, ...none });
    (on as { focus?(): void } | null | undefined)?.focus?.();
    if (on != null) Object.defineProperty(event, 'target', { value: on, configurable: true });
    dispatchEvent(Object.assign(event, more));
    await it.settle();
    return event.defaultPrevented;
  };
  const ctrlS = (on?: Element | null): Promise<boolean> => press('s', { ctrlKey: true }, on);
  const walks = async (way: 1 | -1, on?: Element | null): Promise<boolean> =>
    press('F7', { shiftKey: way < 0 }, on);

  afterEach(async () => {
    it.stage().nav.close();
    await it.settle();
    tab.clear();
    it.kept.delete('lol.files.side');
  });

  test('Ctrl+S saves the open file, wherever in the window the keys are', async () => {
    await open((files) => files.set('a.ts', 'two\n'), 'tree');
    await it.press('a.ts');
    await it.until(() => it.button('Edit') !== undefined);
    await it.press('Edit');
    const places: readonly (readonly [string, () => Element | null])[] = [
      ['its row in the tree', () => find('dialog [role="treeitem"]')],
      ['its tab', () => find('dialog [role="tab"][title]')],
      ['the field that finds a file', () => find('dialog input')],
      ['the file', () => find('dialog textarea')],
      ['nowhere', () => null],
    ];
    for (const [name, place] of places) {
      await it.type('dialog textarea', `typed, then ${name}\n`);
      expect([name, await ctrlS(place())]).toEqual([name, true]);
      await it.until(() => server.files.get('a.ts') === `typed, then ${name}\n`);
      await it.settle();
    }
    // In the list of what has changed.
    await it.type('dialog textarea', 'typed, then the changes\n');
    await press('G', { ctrlKey: true, shiftKey: true });
    await it.until(() => all('dialog [data-row]').length > 0);
    expect(await ctrlS(find('dialog [data-row]'))).toBe(true);
    await it.until(() => server.files.get('a.ts') === 'typed, then the changes\n');
  });

  test('the browser never gets it there, also when there is nothing to save', async () => {
    await open(() => undefined, 'tree');
    expect(await ctrlS(find('dialog [role="treeitem"]'))).toBe(true);
    await it.press('z-same.ts');
    await it.until(() => it.button('Edit') !== undefined);
    expect(await ctrlS(find('dialog [role="treeitem"]'))).toBe(true);
    await it.press('b.png');
    await it.until(() => front() === 'b.png');
    expect(await ctrlS(find('dialog [data-file]'))).toBe(true);
    // Under a sheet the file is not what is meant, and the page is not saved either.
    await it.press('a.ts');
    await it.until(() => it.button('Edit') !== undefined);
    await it.press('Edit');
    await it.type('dialog textarea', 'mine\n');
    await press('?', { shiftKey: true }, find('dialog [role="treeitem"]'));
    await it.until(() => all('dialog').length === 2);
    expect(await ctrlS()).toBe(true);
    await it.settle();
    expect(server.files.get('a.ts')).toBe(FILES['a.ts']);
    it.page().fire(all('dialog').at(-1)?.querySelector('button') as never, 'click');
    await it.until(() => all('dialog').length === 1);
    await ctrlS();
    await it.until(() => server.files.get('a.ts') === 'mine\n');
    expect(it.asked('files.write')).not.toHaveLength(0);
  });

  test('what is rendered has its text saved as well, where something was typed in that', async () => {
    await open(() => undefined, 'tree');
    await it.press('d.md');
    await it.until(() => it.button('Source') !== undefined);
    await it.press('Source');
    await it.until(() => it.button('Edit') !== undefined);
    await it.press('Edit');
    await it.type('dialog textarea', 'mine\n');
    await it.press('Rendered');
    await it.until(() => field() === null);
    expect(await ctrlS(find('dialog [role="treeitem"]'))).toBe(true);
    await it.until(() => server.files.get('d.md') === 'mine\n');
    expect(isIn(find('dialog [data-file]'))).toBe(false);
    // Saved from there the keys stay with it: what they were on is gone.
    await it.type('dialog textarea', 'mine, too\n');
    await it.press('Rendered');
    await it.until(() => field() === null);
    expect(await ctrlS(find('dialog [data-file]'))).toBe(true);
    await it.until(() => server.files.get('d.md') === 'mine, too\n');
    expect(isIn(find('dialog textarea')?.parentNode)).toBe(true);
  });

  const isIn = (one: unknown): boolean => {
    let up = document.activeElement as { readonly parentNode: unknown } | null | undefined;
    while (up != null && up !== one) up = up.parentNode as typeof up;
    return up != null;
  };
  /** One of each kind that F7 meets. */
  const change = (files: Map<string, string>): void => {
    files.set('a.ts', 'ONE\ntwo\nthree\nFOUR\n');
    files.set('b.png', 'another picture');
    files.set('c-empty.ts', '');
    files.set('d.md', 'a longer document\n');
    files.set('e-renamed.ts', 'as it was\n');
    files.set('f-large.ts', 'large\n'.repeat(MAX_FILE_BYTES / 5));
    files.set('g.ts', 'LAST\n');
  };
  /** Until a file is there with what is known of it. */
  const shows = async (name: string): Promise<void> => {
    await it.until(() => front() === name);
    await it.until(
      () =>
        name === 'b.png' ||
        find('dialog pre') !== null ||
        it.button('Next change') !== undefined ||
        find('dialog section section') !== null,
    );
    for (let turn = 0; turn < 5; turn += 1) await it.settle();
  };

  test('F7 goes through all files of the list, past those that have no change to go to', async () => {
    await open((files) => {
      change(files);
      server.commit.set('before.ts', 'as it was\n');
      // Renamed and nothing else: the last commit has the same text under the other name.
      const repo = { branch: 'main', commit: 'c', upstream: null, ahead: 0, behind: 0 };
      it.stage().answer('files.changed', () => ({
        files: CHANGED.map((name) => ({
          ...{ path: `${server.root}/${name}`, name, at: 1 },
          state: name.startsWith('c-') ? ('new' as const) : ('changed' as const),
          ...(name === 'e-renamed.ts' && { was: 'before.ts' }),
        })),
        ...{ more: false, repo: { ...repo, root: server.root } },
      }));
    }, 'changes');
    const row = (): Element | null => find('dialog [data-row]');
    await it.until(() => all('dialog [data-row]').length === CHANGED.length);
    const seen: string[] = [];
    /** Those that did not get the keys, which scroll them. */
    const without: string[] = [];
    for (let presses = 0; presses < 20 && seen.at(-1) !== 'g.ts'; presses += 1) {
      expect(await walks(1, row())).toBe(true);
      await shows(front());
      if (seen.at(-1) !== front()) seen.push(front());
      if (!isIn(find('dialog [data-file]'))) without.push(front());
    }
    expect(without).toEqual([]);
    expect(seen).toEqual(CHANGED);
    // After the last one there is none, and it stays.
    await walks(1, row());
    await it.settle();
    expect(front()).toBe('g.ts');
    const back: string[] = ['g.ts'];
    for (let presses = 0; presses < 20 && back.at(-1) !== 'a.ts'; presses += 1) {
      // From inside of the file as well.
      await walks(-1, find('dialog [data-file]'));
      await shows(front());
      if (back.at(-1) !== front()) back.push(front());
    }
    expect(back).toEqual(CHANGED.toReversed());
    // It comes from below, and begins at the last of its changes.
    const at = () => all('dialog [data-file] [role="status"]').map((one) => one.textContent);
    expect(at()).toContain('2 of 2');
    await walks(-1, find('dialog [data-file]'));
    expect([front(), at().includes('1 of 2')]).toEqual(['a.ts', true]);
  });

  test('from the text it goes on to the next file after the last change, and back', async () => {
    await open(change, 'tree');
    await it.press('a.ts');
    await it.until(() => all('dialog [data-file] ul [data-kind]').length === 2);
    const at = () => find('dialog section section section')?.getAttribute('aria-label');
    await walks(1);
    expect([front(), at()]).toEqual(['a.ts', 'Changed at line 1']);
    await walks(1, find('dialog pre'));
    expect([front(), at()]).toEqual(['a.ts', 'Changed at line 4']);
    await walks(1, find('dialog pre'));
    await it.until(() => front() === 'b.png');
    await walks(-1);
    await it.until(() => front() === 'a.ts');
  });

  test('pressed before it is known what has changed in a file it does not jump over it', async () => {
    await open(change, 'changes');
    const late = Promise.withResolvers<void>();
    it.stage().answer('files.before', async ({ path }) => {
      await late.promise;
      return { text: server.commit.get(path.slice(server.root.length + 1)) ?? null };
    });
    await walks(1);
    await it.until(() => front() === 'a.ts');
    await walks(1);
    await it.settle();
    expect(front()).toBe('a.ts');
    late.resolve();
    await it.until(() => it.button('Next change') !== undefined);
  });
};

describeStage('shells', anywhere, { globals });
