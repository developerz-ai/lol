// Files from this device that are dropped on a folder of the tree: how far they are, and what becomes
// of a name that is taken.
import { afterEach, expect, test } from '@ultimat3/testing';
import { type Driver, describeStage } from '../../../../test/stage';
import { treeGlobals, treePage } from '../../../../test/tree-page';

const arrivals = (it: Driver): void => {
  const { server, row, names, fire, key, held, open, path, asks, leave } = treePage(it);
  afterEach(leave);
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
    expect(it.asked('put')).toEqual([{ path: path('docs/a b.png') }]);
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
    expect(it.asked('put').slice(-2)).toMatchObject([
      { path: path('notes.txt'), seen: expect.any(String) },
      { path: path('x.ts'), seen: expect.any(String) },
    ]);
    // One that came meanwhile is known to the server alone.
    server.files.set('since.ts', 'theirs');
    await bringTo('notes.txt', new File(['mine'], 'since.ts'));
    await it.until(() => asks().includes('Replace since.ts?'));
    await it.press('Keep');
    expect(server.files.get('since.ts')).toBe('theirs');
    // What is no file is never replaced, so nobody is asked.
    await bringTo('notes.txt', new File(['mine'], 'src'));
    await it.until(() => it.text('dialog nav').includes('src: Something of that name is there'));
    expect([server.files.get('src/a.ts'), asks()]).toEqual(['a', '']);
    // An older relay knows none of this.
    server.refuse('put', 'invalid');
    await bringTo('notes.txt', new File(['mine'], 'z.ts'));
    await it.until(() => it.text('dialog nav').includes('z.ts: This relay is older'));
  });

  test('what is written once somebody has said yes stays, and they are asked about that one', async () => {
    await open();
    await bringTo('notes.txt', new File(['one'], 'a.ts'), new File(['mine'], 'notes.txt'));
    await it.until(() => asks() !== '');
    await it.press('Keep');
    await bringTo('notes.txt', new File(['two'], 'a.ts'), new File(['mine'], 'notes.txt'));
    await it.until(() => asks().includes('Replace 2 files'));
    expect(asks()).not.toContain('It has changed in the meantime.');
    // The first one takes its time, and the second waits for it.
    const arrive = server.hold();
    await it.press('Replace');
    server.files.set('notes.txt', 'work');
    arrive();
    await it.until(() => asks().includes('Replace notes.txt?'));
    expect(asks()).toContain('It has changed in the meantime.');
    expect([server.files.get('a.ts'), server.files.get('notes.txt')]).toEqual(['two', 'work']);
    await it.press('Replace');
    await it.until(() => server.files.get('notes.txt') === 'mine');
    expect(asks()).toBe('');
  });

  test('a question waits until the one before it is answered', async () => {
    await open();
    const arrive = server.hold();
    await bringTo('notes.txt', new File(['mine'], 'notes.txt'), new File(['slow'], 'slow.ts'));
    await key('docs', 'Delete');
    await it.until(() => asks().includes('Delete docs?'));
    arrive();
    await it.until(() => server.files.has('slow.ts'));
    await it.settle();
    expect(asks()).toContain('Delete docs?');
    await it.press('Keep');
    await it.until(() => asks().includes('Replace notes.txt?'));
    await it.press('Keep');
    expect([asks(), server.files.get('notes.txt')]).toEqual(['', 'notes']);
  });
};

describeStage('shells', arrivals, { globals: treeGlobals });
