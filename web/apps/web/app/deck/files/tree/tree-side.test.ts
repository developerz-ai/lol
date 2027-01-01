// The tree under a hand and under the keys: how one walks it, and what is made, moved and opened
// in it.
import { afterEach, expect, test } from '@ultimat3/testing';
import { type Driver, describeStage } from '../../../../test/stage';
import { ID, treeGlobals, treePage } from '../../../../test/tree-page';

const tree = (it: Driver): void => {
  const {
    server,
    rows,
    nameOn,
    row,
    names,
    focused,
    fire,
    key,
    menu,
    items,
    entry,
    choose,
    stateOf,
    held,
    isGone,
    field,
    type,
    enter,
    lands,
    openTab,
    fault,
    last,
    open,
    path,
    asks,
    leave,
  } = treePage(it);
  afterEach(leave);
  /** To the whole window, as the browser has it first. */
  const hold = async (press: string, more: object = {}): Promise<void> => {
    const none = { altKey: false, ctrlKey: false, metaKey: false, shiftKey: false, code: '' };
    dispatchEvent(
      Object.assign(new Event('keydown', { cancelable: true }), { key: press, ...none, ...more }),
    );
    await it.settle();
  };

  test('one row has the keys, and they walk, open, go in and come back', async () => {
    await open();
    expect(names()).toEqual(['docs', 'lib', 'src', 'notes.txt']);
    const stops = () => rows().filter((each) => each.getAttribute('tabindex') === '0');
    expect(stops().map(nameOn)).toEqual(['docs']);
    await key('docs', 'ArrowDown');
    await key('lib', 'ArrowDown');
    expect([focused(), stops().map(nameOn)]).toEqual(['src', ['src']]);
    await key('src', 'ArrowRight');
    await it.until(() => names().length === 7);
    expect(names()).toEqual(['docs', 'lib', 'src', ' in', ' a.ts', ' b.test.ts', 'notes.txt']);
    expect(row('src').getAttribute('aria-expanded')).toBe('true');
    expect([
      row('a.ts').getAttribute('aria-posinset'),
      row('a.ts').getAttribute('aria-setsize'),
    ]).toEqual(['2', '3']);
    await key('src', 'ArrowRight');
    expect(focused()).toBe('in');
    await key('in', 'End');
    expect(focused()).toBe('notes.txt');
    await key('notes.txt', 'b');
    expect(focused()).toBe('b.test.ts');
    await key('b.test.ts', 'ArrowLeft');
    expect(focused()).toBe('src');
    await key('src', 'ArrowLeft');
    expect(names()).toHaveLength(4);
    expect(await it.key('dialog [role="treeitem"]', 'F6')).toBe(false);
    // A tree holds its rows and nothing else: the button of a row is in the row, which has its own name.
    expect(held()).toEqual(['none', 'treeitem']);
    expect(rows().map((each) => each.getAttribute('aria-label'))).toEqual(rows().map(nameOn));
    expect(rows().every((each) => each.querySelector('button') !== null)).toBe(true);
  });

  test('a name that is made to read as another shows the sign, and is opened as what it is', async () => {
    const odd = 'invoice\u202efdp.exe';
    await open({ [`src/${odd}`]: 'x', 'src/two\u200b/c.ts': 'c' });
    await key('src', 'ArrowRight');
    await it.until(() => names().length > 4);
    expect(names()).toContain(' invoice\ufffdfdp.exe');
    expect(names()).toContain(' two\ufffd');
    await fire(row('invoice\ufffdfdp.exe'), 'click');
    await it.until(() => it.page().find('dialog [data-file]') !== null);
    expect(last('files.read')).toMatchObject({ path: path(`src/${odd}`) });
    // Nowhere in the window: not on its tab, over its text, or in what shows under the mouse.
    const said = it
      .page()
      .all('dialog [title], dialog [aria-label]')
      .flatMap((one) => [one.getAttribute('title'), one.getAttribute('aria-label')]);
    const all = [it.text('dialog'), ...said].join('\n');
    expect(all).toContain('invoice\ufffdfdp.exe');
    expect(all).not.toMatch(/[\u200b\u202e]/);
  });

  test('a folder that holds one more alone is opened with it, and closed with it', async () => {
    await open();
    await key('lib', 'Enter');
    await it.until(() => names().includes('   x.ts'));
    expect(names()).toEqual(['docs', 'lib', ' deep', '  down', '   x.ts', 'src', 'notes.txt']);
    await key('lib', 'Enter');
    expect(names()).toEqual(['docs', 'lib', 'src', 'notes.txt']);
  });

  test('something new goes where it is asked for, and the field says where that is', async () => {
    await open({ 'tmp/omglol/a.ts': 'a' });
    await key('tmp', 'Enter');
    await it.until(() => names().includes('  a.ts'));
    await menu('tmp');
    await choose('New file');
    await it.until(() => field() !== null);
    expect(lands()).toBe('In tmp');
    await type('notes/today.md');
    expect(lands()).toBe('In tmp/notes');
    await type('../today.md');
    expect(lands()).toBe(`In ${server.root.slice(server.root.lastIndexOf('/') + 1)}`);
    await type('today.md');
    await enter();
    await it.until(() => names().includes(' today.md'));
    expect(last('files.make')).toMatchObject({ path: path('tmp/today.md'), kind: 'file' });
    // By the key beside the row that has the keys, and with none by the folder on top.
    await key('a.ts', 'ArrowUp');
    await hold('n', { altKey: true, code: 'KeyN' });
    await it.until(() => field() !== null);
    expect([lands(), document.activeElement === (field() as never)]).toEqual([
      'In tmp/omglol',
      true,
    ]);
    expect(held()).toEqual(['none', 'treeitem']);
    await fire(field() as never, 'keydown', { key: 'Escape' });
    // Where there is no row it is the folder on top.
    expect(await menu()).toEqual(['New file', 'New folder', 'Collapse all']);
    await choose('New folder');
    await it.until(() => field() !== null);
    expect(lands()).toBe(`In ${server.root.slice(server.root.lastIndexOf('/') + 1)}`);
    await type('made');
    await enter();
    await it.until(() => names().includes('made'));
    expect(last('files.make')).toMatchObject({ path: path('made'), kind: 'dir' });
  });

  test('one press shows a file while the keys stay in the tree, a second one keeps it and goes there', async () => {
    await open();
    await key('notes.txt', 'Enter');
    await it.until(() => it.page().find('dialog [data-file]') !== null);
    const kept = () => it.page().all('dialog [data-kept]').length;
    expect([row('notes.txt').getAttribute('aria-selected'), kept()]).toEqual(['true', 0]);
    await key('notes.txt', 'Enter');
    expect(kept()).toBe(1);
  });

  test('a new file is typed in its folder, with the folders on the way, and stands open', async () => {
    await open();
    expect((await menu('src')).slice(0, 2)).toEqual(['New file', 'New folder']);
    await choose('New file');
    await it.until(() => field() !== null);
    await type('a.ts');
    await it.until(() => fault() !== '');
    expect([fault(), field().getAttribute('aria-invalid')]).toEqual(['This name is taken', 'true']);
    await enter();
    expect(it.asked('files.make').some((each) => JSON.stringify(each).includes(server.root))).toBe(
      false,
    );
    await type('a//b');
    expect(fault()).toBe('This name is not allowed');
    await type('new/d.ts');
    expect(fault()).toBe('');
    await enter();
    await it.until(() => names().includes('  d.ts'));
    expect(last('files.make')).toMatchObject({ path: path('src/new/d.ts'), kind: 'file' });
    expect(field()).toBeNull();
    await it.until(() => it.page().find('dialog [data-file]') !== null);
    expect(openTab()).toBe(path('src/new/d.ts'));
    expect(row('d.ts').getAttribute('data-state')).toBe('new');
  });

  test('Escape leaves the name, and an empty one is left by going elsewhere', async () => {
    await open();
    await it.press('New folder');
    await it.until(() => field() !== null);
    expect(field().getAttribute('aria-label')).toBe('New folder');
    await type('x');
    await fire(field() as never, 'blur');
    expect(field()).not.toBeNull();
    await fire(field() as never, 'keydown', { key: 'Escape' });
    expect(field()).toBeNull();
    await it.press('New file');
    await it.until(() => field() !== null);
    await fire(field() as never, 'blur');
    expect(field()).toBeNull();
    await it.press('New folder');
    await type('made');
    await enter();
    await it.until(() => names().includes('made'));
    expect([focused(), row('made').getAttribute('aria-expanded')]).toEqual(['made', 'true']);
    expect(it.text('dialog [role="tree"]')).toContain('Nothing in here');
  });

  test('F2 calls it otherwise, a path in the name moves it, and its tab goes along', async () => {
    await open();
    await key('notes.txt', 'Enter');
    await key('notes.txt', 'F2');
    await it.until(() => field() !== null);
    expect([field().value, field().getAttribute('aria-label')]).toEqual(['notes.txt', 'Rename']);
    await type('docs/read.txt');
    await enter();
    await it.until(() => names().includes(' read.txt'));
    expect(last('files.move')).toMatchObject({
      from: path('notes.txt'),
      to: path('docs/read.txt'),
    });
    expect(openTab()).toBe(path('docs/read.txt'));
    expect(focused()).toBe('read.txt');
    // Its own name again: nothing is asked.
    const moves = it.asked('files.move').length;
    await key('read.txt', 'F2');
    await it.until(() => field() !== null);
    await enter();
    expect(field()).toBeNull();
    expect(it.asked('files.move')).toHaveLength(moves);
  });

  test('what the server refuses stands under the name, and an older relay is told as that', async () => {
    await open();
    await it.press('New file');
    await it.until(() => field() !== null);
    server.refuse('files.make');
    await type('n.ts');
    await enter();
    await it.until(() => fault() !== '');
    expect(fault()).toBe('files.make was refused.');
    server.refuse('files.make', 'invalid');
    await type('m.ts');
    expect(fault()).toBe('');
    await enter();
    await it.until(() => fault() !== '');
    expect(fault()).toBe('This relay is older than the page and cannot do this yet. Update it.');
  });

  test('the menu has what fits the row, and a changed file shows its changes', async () => {
    await open();
    expect(await menu('notes.txt')).toEqual([
      ...['New file', 'New folder', 'Rename', 'Delete', 'Copy path', 'Copy relative path'],
      ...['Open terminal here', 'New task about this'],
    ]);
    const list = () => it.page().find('dialog [role="menu"]');
    const press = (key: string) => fire(list() as never, 'keydown', { key });
    const on = (): string => entry(document.activeElement as never)[0] ?? '';
    // Each with its key beside it, where it has one.
    expect(items().map(entry)).toEqual([
      ...[['New file', 'Alt N'], ['New folder'], ['Rename', 'F2'], ['Delete', 'Del']],
      ...[['Copy path', 'Ctrl C'], ['Copy relative path'], ['Open terminal here']],
      ['New task about this'],
    ]);
    expect(on()).toBe('New file');
    await press('ArrowUp');
    expect(on()).toBe('New task about this');
    await press('ArrowDown');
    await press('d');
    expect(on()).toBe('Delete');
    await press('End');
    await press('Home');
    expect(on()).toBe('New file');
    await press('Escape');
    expect([list(), focused()]).toEqual([null, 'notes.txt']);
    const copied: string[] = [];
    Object.defineProperty(navigator, 'clipboard', {
      configurable: true,
      value: { writeText: async (text: string) => void copied.push(text) },
    });
    // What is marked on the page goes before the row.
    let isMarked = true;
    Object.assign(document, { getSelection: () => ({ isCollapsed: !isMarked }) });
    await key('notes.txt', 'c', { ctrlKey: true });
    isMarked = false;
    await menu('notes.txt');
    await choose('Copy path');
    await menu('notes.txt');
    await choose('Copy relative path');
    await key('notes.txt', 'c', { ctrlKey: true });
    Reflect.deleteProperty(navigator, 'clipboard');
    Reflect.deleteProperty(document, 'getSelection');
    expect(copied).toEqual([path('notes.txt'), 'notes.txt', path('notes.txt')]);

    server.files.set('notes.txt', 'other');
    server.files.delete('docs/web.md');
    it.stage().nav.close();
    await it.settle();
    const box = it.stage().deck.session(ID)?.box ?? '';
    it.stage().nav.open({ name: 'files', box, of: ID, dir: server.root });
    await it.until(() => stateOf('notes.txt') === 'changed');
    expect((await menu('notes.txt')).slice(-2)).toEqual(['New task about this', 'Show changes']);
    expect(items()).toHaveLength(9);
    await press('Escape');
    await it.press('docs');
    await it.until(() => names().includes(' web.md'));
    expect(await menu('web.md')).toEqual(['Copy path', 'Copy relative path', 'Show changes']);
  });

  test('a terminal opens in the folder of the row, a task is about it', async () => {
    await open();
    await menu('src');
    await choose('Open terminal here');
    await it.until(() => it.stage().nav.sheet() === undefined);
    expect(last('session.start')).toMatchObject({ dir: path('src'), kind: 'shell' });
    await open();
    await menu('notes.txt');
    await choose('New task about this');
    expect(it.stage().nav.sheet()).toMatchObject({
      ...{ name: 'start', dir: server.root, text: '@notes.txt ' },
    });
  });

  /** As a browser tells of files that are dragged in from elsewhere: what they are only at the drop. */
  const fromOutside = (...all: readonly (File | 'folder')[]) => ({
    types: ['Files'],
    files: all.map((each) => (each === 'folder' ? new File([], 'photos') : each)),
    items: all.map((each) => ({
      kind: 'file',
      webkitGetAsEntry: () => ({ isDirectory: each === 'folder' }),
    })),
  });
  const bringTo = async (name: string, ...all: readonly (File | 'folder')[]): Promise<void> => {
    const root = it.page().find('dialog [role="tree"]') as never;
    const dataTransfer = fromOutside(...all);
    await fire(root, 'dragover', { target: row(name), dataTransfer });
    expect(row(name).getAttribute('data-landing') ?? 'its folder').not.toBe('false');
    await fire(root, 'drop', { target: row(name), dataTransfer });
  };

  test('files from this device are dropped on a folder, and show how far they are', async () => {
    await open();
    const arrive = server.hold();
    await bringTo('docs', new File(['12345678'], 'a b.png'), new File(['n'], 'new.ts'));
    const coming = (): readonly string[] =>
      it
        .page()
        .all('dialog [role="treeitem"]')
        .filter((each) => !each.hasAttribute('tabindex'))
        .map((each) => each.textContent);
    await it.until(() => coming()[0] === 'a b.png50 %');
    expect(coming()).toEqual(['a b.png50 %', 'new.ts0 %']);
    expect(held()).toEqual(['none', 'treeitem']);
    // The second one waits for the first, and is given up meanwhile.
    await it.press('Stop sending new.ts');
    expect(coming()).toEqual(['a b.png50 %']);
    arrive();
    await it.until(() => names().includes(' a b.png'));
    expect([coming(), names().includes(' new.ts')]).toEqual([[], false]);
    expect(it.asked('put')).toEqual([{ path: path('docs/a b.png'), isOver: false }]);
    expect(server.files.get('docs/a b.png')).toBe('12345678');
    expect(row('a b.png').getAttribute('tabindex')).toBe('0');
  });

  test('what has such a name is replaced only when somebody says so, and never a folder', async () => {
    await open();
    const sent = () => it.asked('put').length;
    const before = sent();
    // On a file it is the folder that one is in.
    await bringTo('notes.txt', new File(['mine'], 'notes.txt'), new File(['x'], 'x.ts'), 'folder');
    await it.until(() => asks() !== '');
    expect(asks()).toContain('Replace notes.txt?');
    expect(it.text('dialog nav')).toContain('A folder cannot be dropped here.');
    expect([server.files.get('notes.txt'), server.files.get('x.ts')]).toEqual(['notes', 'x']);
    await it.press('Keep');
    // Of what the folder is known to have nothing was sent before the question.
    expect([server.files.get('notes.txt'), sent()]).toEqual(['notes', before + 1]);
    await bringTo('notes.txt', new File(['mine'], 'notes.txt'), new File(['y'], 'x.ts'));
    await it.until(() => asks() !== '');
    expect(asks()).toMatch(/Replace 2 files in tree-\d+\?/);
    expect(asks()).toContain('notes.txt, x.ts.');
    await it.press('Replace');
    await it.until(() => server.files.get('x.ts') === 'y');
    expect(server.files.get('notes.txt')).toBe('mine');
    expect(it.asked('put').slice(-2)).toEqual([
      { path: path('notes.txt'), isOver: true },
      { path: path('x.ts'), isOver: true },
    ]);
    // One that came meanwhile is known to the server alone.
    server.files.set('since.ts', 'theirs');
    await bringTo('notes.txt', new File(['mine'], 'since.ts'));
    await it.until(() => asks().includes('Replace since.ts?'));
    await it.press('Keep');
    expect(server.files.get('since.ts')).toBe('theirs');
    await bringTo('notes.txt', new File(['mine'], 'src'));
    await it.until(() => asks() !== '');
    await it.press('Replace');
    await it.until(() => it.text('dialog nav').includes('src: Something of that name is there'));
    expect(server.files.get('src/a.ts')).toBe('a');
    // An older relay knows none of this.
    server.refuse('put', 'invalid');
    await bringTo('notes.txt', new File(['mine'], 'z.ts'));
    await it.until(() => it.text('dialog nav').includes('z.ts: This relay is older'));
  });

  test('a file is dropped on a folder, and a folder only when somebody says so', async () => {
    await open();
    const [root = ''] = ['dialog [role="tree"]'];
    const line = row;
    const data = { setData: () => undefined, effectAllowed: '' };
    const drag = async (from: string, to: string | undefined): Promise<void> => {
      await fire(root, 'dragstart', { target: line(from), dataTransfer: data });
      const over = to === undefined ? it.page().find(root) : line(to);
      await fire(root, 'dragover', { target: over });
      if (to !== undefined) expect(line(to)?.getAttribute('data-landing')).toBe('true');
      await fire(root, 'drop', { target: over });
      expect(it.page().all('dialog [data-landing]')).toHaveLength(0);
    };
    await drag('notes.txt', 'docs');
    await it.until(() => isGone('notes.txt'));
    expect(last('files.move')).toMatchObject({ to: path('docs/notes.txt') });
    const moves = it.asked('files.move').length;
    await drag('docs', 'src');
    await it.until(() => it.button('Move docs') !== undefined);
    expect(it.asked('files.move')).toHaveLength(moves);
    await it.press('Move docs');
    await it.until(() => isGone('docs'));
    expect(last('files.move')).toMatchObject({ from: path('docs'), to: path('src/docs') });
    // Nowhere else than it is: no folder is told apart, and nothing moves.
    await fire(root, 'dragstart', { target: line('src'), dataTransfer: data });
    await fire(root, 'dragover', { target: it.page().find(root) });
    await fire(root, 'dragleave', { relatedTarget: null });
    await fire(root, 'dragend');
    expect(it.asked('files.move')).toHaveLength(moves + 1);
    // Refused, it is told over the tree.
    server.refuse('files.move');
    await key('src', 'ArrowRight');
    await it.until(() => names().includes(' a.ts'));
    await drag('a.ts', 'lib');
    await it.until(() => it.text('dialog nav').includes('files.move was refused.'));
  });

  test('the folder on top is another one by its parts, and all folders close at once', async () => {
    await open();
    const { root } = server;
    await it.press('src');
    await it.until(() => names().includes(' in'));
    await menu();
    await choose('Collapse all');
    expect(names()).toHaveLength(4);
    it.stage().nav.close();
    await it.settle();
    const box = it.stage().deck.session(ID)?.box ?? '';
    it.stage().nav.open({ name: 'files', box, of: ID, dir: `${root}/src/in` });
    await it.until(() => names().includes('c.ts'));
    await it.until(() => it.button('src') !== undefined);
    await it.press('src');
    await it.until(() => names().includes('b.test.ts'));
    expect(names()).toEqual(['in', ' c.ts', 'a.ts', 'b.test.ts']);
    await it.press('Parent folder');
    await it.until(() => names().includes('notes.txt'));
  });
};

describeStage('shells', tree, { globals: treeGlobals });
