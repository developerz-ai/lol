// A new file, from Enter on its name until it is there: what is typed meanwhile, and who has gone on.
import { afterAll, afterEach, beforeAll, expect, test } from '@ultimat3/testing';
import { EMPTY_STAMP } from '@web/protocol';
import { fakeField } from '../../../../test/fake-field';
import { type Driver, describeStage } from '../../../../test/stage';
import { treeGlobals, treePage } from '../../../../test/tree-page';

const newFile = (it: Driver): void => {
  const page = treePage(it);
  const { server, row, names, focused, fire, key, isGone } = page;
  const { field, type, enter, openTab, fault, open, path, again, leave } = page;
  afterEach(leave);
  let takeAway = (): void => {};
  beforeAll(() => {
    takeAway = fakeField(it, () => true);
  });
  afterAll(() => takeAway());

  test('what is typed for a new file before it is there arrives in it, in order and once', async () => {
    await open();
    const { promise: made, resolve: make } = Promise.withResolvers<void>();
    const { promise: listed, resolve: list } = Promise.withResolvers<void>();
    await it.press('New file');
    await it.until(() => field() !== null);
    await type('n.md');
    it.stage().answer('files.make', async () => {
      await made;
      server.files.set('n.md', '');
      return null;
    });
    it.stage().answer('files.list', async ({ dir }) => {
      await listed;
      return { dir, entries: [{ name: 'n.md', kind: 'file', size: 0 }], more: false };
    });
    /** Where the next letter goes. */
    const own = () => document.activeElement as unknown as HTMLTextAreaElement & Element;
    const letter = async (key: string): Promise<void> => {
      own().value += key;
      await fire(own() as never, 'input');
    };
    await enter();
    expect([own().nodeName, field() !== null]).toEqual(['TEXTAREA', true]);
    for (const key of '# H') await letter(key);
    make();
    await it.until(() => it.page().find('dialog [data-file] textarea') !== null);
    // Its folder is still to be read, and nobody waits for that.
    expect(field()).not.toBeNull();
    const text = it.page().find('dialog [data-file] textarea') as unknown as HTMLTextAreaElement;
    expect([own() === (text as never), text.value, text.selectionStart]).toEqual([true, '# H', 3]);
    for (const key of 'i!') await letter(key);
    list();
    await it.until(() => field() === null);
    expect([own() === (text as never), text.value]).toEqual([true, '# Hi!']);
    it.stage().answer('files.write', ({ text: kept, stamp }) => {
      if (stamp === EMPTY_STAMP) server.files.set('n.md', kept);
      return { stamp: 'next' };
    });
    await it.press('Save');
    await it.until(() => server.files.get('n.md') === '# Hi!');
  });

  test('refused, what was typed for the new file waits for the name that is taken for it', async () => {
    await open();
    await it.press('New file');
    await it.until(() => field() !== null);
    const { promise: refused, resolve: refuse } = Promise.withResolvers<void>();
    it.stage().answer('files.make', async () => {
      await refused;
      throw it.stage().refuse({ code: 'not_allowed', message: 'Not here.' });
    });
    await type('n.ts');
    await enter();
    const early = document.activeElement as unknown as HTMLTextAreaElement & Element;
    early.value = 'mine';
    await fire(early as never, 'input');
    refuse();
    await it.until(() => fault() === 'Not here.');
    expect(document.activeElement === (field() as never)).toBe(true);
    it.stage().answer('files.make', () => {
      server.files.set('m.ts', '');
      return null;
    });
    it.stage().answer('files.read', () => ({ text: '', stamp: EMPTY_STAMP }));
    await type('m.ts');
    await enter();
    await it.until(() => it.page().find('dialog [data-file] textarea') !== null);
    const text = it.page().find('dialog [data-file] textarea') as unknown as HTMLTextAreaElement;
    expect([openTab(), text.value]).toEqual([`${path('m.ts')}\nNot saved`, 'mine']);
    await it.press('Discard');
  });

  const inFile = () =>
    it.page().find('dialog [data-file] textarea') as unknown as
      | (HTMLTextAreaElement & Element)
      | null;
  /** Where all stands that is not saved and has no tab. */
  const unsaved = (name: string) => it.page().find(`dialog button[title="${path(name)}"]`);
  /** Types these into what has the keys. */
  const typeOn = async (words: string): Promise<void> => {
    const on = document.activeElement as unknown as HTMLTextAreaElement & Element;
    on.value += words;
    await fire(on as never, 'input');
  };
  /** Enter on a new name, which the server answers only when the returned function is called. */
  const makeLate = async (name: string, isRefused = false): Promise<() => void> => {
    const { promise, resolve } = Promise.withResolvers<void>();
    it.stage().answer('files.make', async () => {
      await promise;
      if (isRefused) throw it.stage().refuse({ code: 'not_allowed', message: 'Not here.' });
      server.files.set(name, '');
      return null;
    });
    await it.press('New file');
    await it.until(() => field() !== null);
    await type(name);
    await enter();
    return resolve;
  };

  test('a name that unsaved text has is not given to a new file: that text would be gone', async () => {
    await open();
    await key('notes.txt', 'Enter');
    await it.press('Edit');
    await it.type('dialog textarea', 'older');
    server.files.delete('notes.txt');
    await again();
    await it.until(() => !names().includes('notes.txt') || isGone('notes.txt'));
    const makes = it.asked('files.make').length;
    await it.press('New file');
    await it.until(() => field() !== null);
    await type('notes.txt');
    await enter();
    await it.until(() => fault() !== '');
    expect(fault()).toBe(
      'There is unsaved text under the name notes.txt. Save it or throw it away first.',
    );
    expect(document.activeElement === (field() as never)).toBe(true);
    expect(it.asked('files.make')).toHaveLength(makes);
    expect(inFile()?.value).toBe('older');
    await it.press('Throw my text away');
  });

  test('made again while it is still in front, a file has what was typed for it', async () => {
    for (const isElsewhere of [false, true]) {
      await open();
      await key('notes.txt', 'Enter');
      await it.until(() => it.text('dialog [data-file] pre') !== '');
      server.files.delete('notes.txt');
      await again();
      await it.until(() => it.button('Save') === undefined && inFile() === null);
      const make = await makeLate('notes.txt');
      await typeOn('mine');
      // Somebody presses on the empty file itself, and has not gone anywhere.
      if (isElsewhere) (it.page().find('dialog [data-file]') as unknown as HTMLElement).focus();
      make();
      await it.until(() => inFile()?.value === 'mine');
      expect(document.activeElement === (inFile() as never)).toBe(true);
      await it.type('dialog textarea', '');
      await leave();
    }
  });

  test('who has gone on by the time a file is there, or refused, is not called back', async () => {
    await open();
    const make = await makeLate('n.ts');
    await typeOn('mine');
    await fire(row('notes.txt'), 'click');
    (row('notes.txt') as unknown as HTMLElement).focus();
    make();
    await it.until(() => names().includes('n.ts'));
    await it.until(() => field() === null);
    expect([focused(), openTab()]).toEqual(['notes.txt', path('notes.txt')]);
    // What was typed for it waits where all does that is not saved and has no tab.
    expect(it.text('dialog h3')).toContain('Not saved');
    await fire(unsaved('n.ts') ?? 'none', 'click');
    await it.until(() => inFile()?.value === 'mine');
    await it.type('dialog textarea', '');

    const refuse = await makeLate('o.ts', true);
    (row('notes.txt') as unknown as HTMLElement).focus();
    refuse();
    await it.until(() => fault() === 'Not here.');
    expect(focused()).toBe('notes.txt');
  });

  test('the field for the next name, opened meanwhile, stays as it is', async () => {
    await open();
    for (const isRefused of [false, true]) {
      const answer = await makeLate(isRefused ? 'o.ts' : 'n.ts', isRefused);
      await typeOn('mine');
      await key('src', 'ArrowDown');
      await it.press('New file');
      // It is another one, and not that of the name that is waited for.
      await it.until(() => field().value === '' && !field().readOnly);
      await type('next.ts');
      answer();
      await it.until(() =>
        isRefused ? it.text().includes('Not here.') : names().includes('n.ts'),
      );
      await it.settle();
      expect([field().value, document.activeElement === (field() as never)]).toEqual([
        'next.ts',
        true,
      ]);
      await fire(field() as never, 'keydown', { key: 'Escape' });
      // What was typed in the one before is there either way, and can be saved.
      await it.until(() => unsaved(isRefused ? 'o.ts' : 'n.ts') !== null);
    }
    await fire(unsaved('o.ts') ?? 'none', 'click');
    await it.until(() => inFile()?.value === 'mine');
    await it.press('Throw my text away');
    await fire(unsaved('n.ts') ?? 'none', 'click');
    await it.until(() => inFile()?.value === 'mine');
    await it.type('dialog textarea', '');
  });

  test('who has gone on by the time something has its new name is not called back', async () => {
    await open();
    const { promise, resolve: move } = Promise.withResolvers<void>();
    it.stage().answer('files.move', async () => {
      await promise;
      server.files.set('later.txt', server.files.get('notes.txt') ?? '');
      server.files.delete('notes.txt');
      return null;
    });
    await key('notes.txt', 'F2');
    await it.until(() => field() !== null);
    await type('later.txt');
    await enter();
    await fire(row('src'), 'click');
    (row('src') as unknown as HTMLElement).focus();
    move();
    await it.until(() => names().includes('later.txt') && field() === null);
    expect(focused()).toBe('src');
  });
};

describeStage('shells', newFile, { globals: treeGlobals });
