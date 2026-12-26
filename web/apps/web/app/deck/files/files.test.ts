// The files of a folder, as somebody uses them: from a terminal, to a file, and back.
import { afterEach, expect, test } from '@ultimat3/testing';
import { describeStage } from '../../../test/stage';
import { draftOf, hasDrafts, keepDraft } from './drafts';
import { readText, withEnds } from './line-ends';

test('what is shown is saved with the ends its lines had, and one with both is only read', () => {
  for (const text of ['', 'a', 'a\nb\n', 'a\r\nb\r\n', '\ufeffa\r\n']) {
    const { text: shown, ends } = readText(text);
    if (ends === null) expect.unreachable(`no ends in ${JSON.stringify(text)}`);
    expect(shown).not.toContain('\r');
    expect(withEnds(shown, ends)).toBe(text);
  }
  expect(readText('a\r\nb\n').ends).toBeNull();
  expect(readText('a\rb').ends).toBeNull();
});

test('a draft is of one file of one server, and gone once it is saved', () => {
  const draft = { text: 'mine', stamp: 'x', ends: '\n' } as const;
  keepDraft('home/1', '/a', draft);
  expect([draftOf('home/1', '/a'), draftOf('home/2', '/a'), hasDrafts()]).toEqual([
    draft,
    undefined,
    true,
  ]);
  keepDraft('home/1', '/a', undefined);
  expect(hasDrafts()).toBe(false);
});

describeStage('shells', (it) => {
  const text = () => it.page().find('dialog textarea');
  let kept = '';
  const serve = (): void => {
    const dir = it.stage().deck.session('home/9')?.dir ?? '';
    kept = 'one\r\ntwo\r\n';
    it.stage().answer('files.changed', () => [
      { path: `${dir}/src/a.ts`, name: 'src/a.ts', state: 'changed' },
      { path: `${dir}/old.ts`, name: 'old.ts', state: 'gone' },
    ]);
    it.stage().answer('files.list', ({ dir: asked }) => ({
      dir: asked,
      entries:
        asked === dir
          ? [
              { name: '.git', kind: 'dir', size: 1 },
              { name: 'src', kind: 'dir', size: 1 },
              { name: 'README.md', kind: 'file', size: 1 },
            ]
          : [{ name: 'a.ts', kind: 'file', size: 1 }],
      more: false,
    }));
    it.stage().answer('files.read', () => ({ text: kept, stamp: `of ${kept}` }));
    it.stage().answer('files.write', ({ text: next, stamp }) => {
      if (stamp !== `of ${kept}`) {
        throw it.stage().refuse({ code: 'changed', message: 'The file has changed meanwhile.' });
      }
      kept = next;
      return { stamp: `of ${kept}` };
    });
  };
  const open = async (): Promise<void> => {
    await it.until(() => it.stage().deck.session('home/9') !== undefined);
    serve();
    await it.press('Files');
    await it.until(() => it.text('dialog').includes('README.md'));
  };
  afterEach(async () => {
    it.stage().nav.close();
    await it.settle();
  });

  test('from the folder of the terminal: what changed, then the tree, folder by folder', async () => {
    await open();
    const { box, dir } = it.stage().deck.session('home/9') ?? {};
    expect(it.asked('files.list')).toEqual([{ box, dir }]);
    expect(it.text('dialog')).toMatch(
      /Changed.*src\/a\.ts.*changed.*old\.ts.*gone.*src.*README\.md/,
    );
    expect(it.text('dialog')).not.toContain('.git');
    await it.press('src');
    await it.until(() => it.asked('files.list').length === 2);
    expect(it.asked('files.list').at(-1)).toEqual({ box, dir: `${dir}/src` });
    expect(it.button('a.ts')).toBeDefined();
  });

  test('a small change is saved with the ends of its lines, and Ctrl+S does it', async () => {
    await open();
    await it.press('src/a.ts');
    await it.until(() => text() !== null);
    expect(text()?.value).toBe('one\ntwo\n');
    expect(it.button('Save')?.hasAttribute('disabled')).toBe(true);
    await it.type('dialog textarea', 'one\n2\n');
    expect(it.text('dialog')).toContain('Not saved');
    await it.key('dialog textarea', 's', { ctrlKey: true });
    await it.until(() => it.text('dialog').includes('Saved'));
    expect(kept).toBe('one\r\n2\r\n');
    await it.type('dialog textarea', 'one\n3\n');
    await it.press('Save');
    expect(kept).toBe('one\r\n3\r\n');
  });

  test('closed without a save the text is there again, also when the file is another by then', async () => {
    await open();
    await it.press('src/a.ts');
    await it.until(() => text() !== null);
    await it.type('dialog textarea', 'mine\n');
    it.stage().nav.close();
    await it.settle();
    kept = 'by an agent\n';
    await it.press('Files');
    await it.press('src/a.ts');
    await it.until(() => text() !== null);
    expect(text()?.value).toBe('mine\n');
    await it.press('Save');
    expect(it.text('dialog')).toContain('The file has changed meanwhile.');
    expect([kept, text()?.value]).toEqual(['by an agent\n', 'mine\n']);
    await it.press('Open what is on the server');
    await it.until(() => text()?.value === 'by an agent\n');
  });

  /** Opened, written in and closed again. */
  const leave = async (words: string): Promise<void> => {
    await open();
    await it.press('src/a.ts');
    await it.until(() => text() !== null);
    await it.type('dialog textarea', words);
    it.stage().nav.close();
    await it.settle();
  };

  test('what was typed is there also when the file is not, or cannot be written any more', async () => {
    await leave('mine\n');
    it.stage().answer('files.read', () => {
      throw it.stage().refuse({ code: 'not_found', message: 'It is not there any more.' });
    });
    await it.press('Files');
    await it.press('src/a.ts');
    await it.until(() => text() !== null);
    expect(text()?.value).toBe('mine\n');
    expect(it.text('dialog')).toContain('It is not there any more.');
    // Both ends by now: what was typed is of a file that had one.
    it.stage().nav.close();
    await it.settle();
    it.stage().answer('files.read', () => ({ text: 'a\r\nb\n', stamp: 'other' }));
    await it.press('Files');
    await it.press('src/a.ts');
    await it.until(() => text() !== null);
    expect([text()?.value, text()?.hasAttribute('readonly')]).toEqual(['mine\n', false]);
    it.stage().answer('files.read', () => {
      throw it.stage().refuse({ code: 'not_found', message: 'It is not there any more.' });
    });
    it.stage().nav.close();
    await it.settle();
    await it.press('Files');
    await it.press('src/a.ts');
    await it.until(() => it.button('Throw my text away') !== undefined);
    await it.press('Throw my text away');
    expect(text()).toBeNull();
    await it.press('src/a.ts');
    await it.until(() => it.text('dialog').includes('It is not there any more.'));
    expect(text()).toBeNull();
  });

  test('what was typed goes only once the text of the server is here', async () => {
    await leave('mine\n');
    kept = 'by an agent\n';
    await it.press('Files');
    await it.press('src/a.ts');
    await it.until(() => text() !== null);
    await it.press('Save');
    it.stage().answer('files.read', () => {
      throw it.stage().refuse({ code: 'offline', message: 'The server is away.' });
    });
    await it.press('Open what is on the server');
    await it.until(() => it.text('dialog').includes('The server is away.'));
    it.stage().nav.close();
    await it.settle();
    it.stage().answer('files.read', () => ({ text: kept, stamp: `of ${kept}` }));
    await it.press('Files');
    await it.press('src/a.ts');
    await it.until(() => text() !== null);
    expect(text()?.value).toBe('mine\n');
    await it.press('Save');
    await it.press('Open what is on the server');
    await it.until(() => text()?.value === 'by an agent\n');
  });

  test('opened again while a save is on its way it waits for that, and goes on from there', async () => {
    await open();
    await it.press('src/a.ts');
    await it.until(() => text() !== null);
    await it.type('dialog textarea', 'one\n2\n');
    const answer = Promise.withResolvers<void>();
    it.stage().answer('files.write', async ({ text: next }) => {
      await answer.promise;
      kept = next;
      return { stamp: `of ${kept}` };
    });
    await it.press('Save');
    it.stage().nav.close();
    await it.settle();
    await it.press('Files');
    await it.press('src/a.ts');
    await it.settle();
    expect(text()).toBeNull();
    answer.resolve();
    await it.until(() => text()?.value === 'one\n2\n');
    await it.type('dialog textarea', 'one\n2\n3\n');
    await it.press('Save');
    await it.until(() => it.text('dialog').includes('Saved'));
    expect(kept).toBe('one\r\n2\r\n3\r\n');
  });

  test('what cannot be read says why, and one with two kinds of ends cannot be written', async () => {
    await open();
    it.stage().answer('files.read', () => {
      throw it.stage().refuse({ code: 'not_text', message: 'This is no text file.' });
    });
    await it.press('README.md');
    await it.until(() => it.text('dialog').includes('This is no text file.'));
    expect(text()).toBeNull();
    it.stage().answer('files.read', () => ({ text: 'a\r\nb\n', stamp: 'x' }));
    await it.press('src/a.ts');
    await it.until(() => text() !== null);
    expect(text()?.hasAttribute('readonly')).toBe(true);
    expect(it.button('Save')).toBeUndefined();
  });
});
