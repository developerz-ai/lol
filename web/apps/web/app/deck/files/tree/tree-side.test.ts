// The tree under a hand and under the keys: how one walks it, and what is made, moved and opened
// in it.
import { afterEach, expect, test } from '@ultimat3/testing';
import { type Driver, describeStage } from '../../../../test/stage';
import { type Element, ID, treeGlobals, treePage } from '../../../../test/tree-page';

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
    choose,
    stateOf,
    isGone,
    field,
    type,
    enter,
    fault,
    last,
    open,
    path,
    leave,
  } = treePage(it);
  afterEach(leave);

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
  });

  test('folders that hold nothing but the next one are one row', async () => {
    await open();
    await key('lib', 'Enter');
    await it.until(() => names().includes(' x.ts'));
    expect(names()).toEqual(['docs', 'lib/deep/down', ' x.ts', 'src', 'notes.txt']);
    await key('lib/deep/down', 'Enter');
    expect(names()).toEqual(['docs', 'lib/deep/down', 'src', 'notes.txt']);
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
    expect(it.page().find('dialog [role="tab"][title]')?.getAttribute('title')).toBe(
      path('src/new/d.ts'),
    );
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
    expect(it.page().find('dialog [role="tab"][title]')?.getAttribute('title')).toBe(
      path('docs/read.txt'),
    );
    expect(focused()).toBe('read.txt');
    // Its own name again: nothing is asked.
    const moves = it.asked('files.move').length;
    await key('read.txt', 'F2');
    await it.until(() => field() !== null);
    await enter();
    expect(field()).toBeNull();
    expect(it.asked('files.move')).toHaveLength(moves);
  });

  test('the last folder of a chain is called otherwise in the row of the chain', async () => {
    await open();
    // What is in it is known once it was open.
    await it.press('lib');
    await it.until(() => names().includes('lib/deep/down'));
    await key('lib/deep/down', 'ArrowLeft');
    expect(names()).toEqual(['docs', 'lib/deep/down', 'src', 'notes.txt']);
    await key('lib/deep/down', 'F2');
    await it.until(() => field() !== null);
    expect([field().value, names()]).toEqual(['down', ['docs', 'src', 'notes.txt']]);
    await type('up');
    await enter();
    // The last commit has it under the old name: that one is told of beside it.
    await it.until(() => names().includes(' up'));
    expect(isGone('down')).toBe(true);
    expect(last('files.move')).toMatchObject({
      from: path('lib/deep/down'),
      to: path('lib/deep/up'),
    });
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

  test('the menu has what fits the row, and a changed file shows its changes or goes back', async () => {
    await open();
    expect(await menu('notes.txt')).toEqual([
      ...['New file', 'New folder', 'Rename', 'Delete', 'Copy path', 'Copy relative path'],
      ...['Open terminal here', 'New task about this'],
    ]);
    const list = () => it.page().find('dialog [role="menu"]');
    const items = () => it.page().all('dialog [role="menuitem"]');
    const press = (key: string) => fire(list() as never, 'keydown', { key });
    const on = (): string => (document.activeElement as never as Element).textContent;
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
    expect((await menu('notes.txt')).slice(-2)).toEqual(['Show changes', 'Roll back']);
    expect(items()).toHaveLength(10);
    await choose('Roll back');
    await it.until(() => it.text('dialog').includes('Roll back notes.txt?'));
    await it.press('Roll back');
    await it.until(() => stateOf('notes.txt') === null);
    expect(server.files.get('notes.txt')).toBe('notes');
    // Of a file that is gone nothing is lost by it, and nobody is asked.
    await it.press('docs');
    await it.until(() => names().includes(' web.md'));
    expect(await menu('web.md')).toEqual([
      ...['Copy path', 'Copy relative path', 'Show changes', 'Roll back'],
    ]);
    await choose('Roll back');
    await it.until(() => server.files.has('docs/web.md'));
    await it.until(() => row('web.md').getAttribute('data-gone') === null);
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

  test('a file is dropped on a folder, and a folder only when somebody says so', async () => {
    await open();
    const [root = ''] = ['dialog [role="tree"]'];
    const line = (name: string) => row(name).parentNode as Element;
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
    await it.press('Collapse all');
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
