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
    it.stage().answer('files.changed', () => ({
      files: [
        { path: `${dir}/src/a.ts`, name: 'src/a.ts', state: 'changed' },
        { path: `${dir}/old.ts`, name: 'old.ts', state: 'gone' },
      ],
      more: false,
    }));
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
    expect(it.button('old.ts')?.hasAttribute('disabled')).toBe(true);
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

  const gone = (): void => {
    const dir = it.stage().deck.session('home/9')?.dir ?? '';
    it.stage().answer('files.read', () => {
      throw it.stage().refuse({ code: 'not_found', message: 'It is not there any more.' });
    });
    it.stage().answer('files.list', () => ({ dir, entries: [], more: false }));
  };
  const again = async (name: string): Promise<void> => {
    it.stage().nav.close();
    await it.settle();
    await it.press('Files');
    await it.until(() => it.button(name) !== undefined);
    await it.press(name);
    await it.until(() => text() !== null);
  };

  test('what was typed is reached when git says that the file is gone, or nothing at all', async () => {
    await leave('mine\n');
    gone();
    const dir = it.stage().deck.session('home/9')?.dir ?? '';
    it.stage().answer('files.changed', () => ({
      files: [{ path: `${dir}/src/a.ts`, name: 'src/a.ts', state: 'gone' }],
      more: true,
    }));
    await again('src/a.ts');
    expect(text()?.value).toBe('mine\n');
    await it.until(() => it.text('dialog').includes('It is not there any more.'));
    expect(it.text('dialog')).toContain('There are more.');
    // One that git never knew is in no list of its.
    it.stage().answer('files.changed', () => ({ files: [], more: false }));
    await again(`${dir}/src/a.ts`);
    expect([text()?.value, it.text('dialog')]).toEqual([
      'mine\n',
      expect.stringMatching('Not saved'),
    ]);
    await it.until(() => it.button('Throw my text away') !== undefined);
    await it.press('Throw my text away');
    expect(text()).toBeNull();
    await it.until(() => it.button(`${dir}/src/a.ts`) === undefined);
  });

  test('what was typed can be written although the file has two kinds of ends by now', async () => {
    await leave('mine\n');
    kept = 'a\r\nb\n';
    await again('src/a.ts');
    await it.until(() => it.asked('files.read').length > 1);
    expect([text()?.value, text()?.hasAttribute('readonly')]).toEqual(['mine\n', false]);
    await it.press('Save');
    await it.press('Open what is on the server');
    await it.until(() => text()?.hasAttribute('readonly') === true);
  });

  test('typed back to what the server has, the next change is one of that', async () => {
    await leave('mine\n');
    kept = 'by an agent\n';
    await again('src/a.ts');
    await it.until(() => it.asked('files.read').length > 1);
    await it.settle();
    await it.type('dialog textarea', 'by an agent\n');
    expect(it.button('Save')?.hasAttribute('disabled')).toBe(true);
    await it.type('dialog textarea', 'by an agent\nand me\n');
    await it.press('Save');
    await it.until(() => it.text('dialog').includes('Saved'));
    expect(kept).toBe('by an agent\nand me\n');
  });

  test('a look at the server’s text that was asked for in a closed window drops nothing', async () => {
    await leave('mine\n');
    kept = 'by an agent\n';
    await again('src/a.ts');
    await it.press('Save');
    const late = Promise.withResolvers<void>();
    it.stage().answer('files.read', async () => {
      await late.promise;
      return { text: kept, stamp: `of ${kept}` };
    });
    await it.press('Open what is on the server');
    await again('src/a.ts');
    await it.type('dialog textarea', 'mine, and more\n');
    late.resolve();
    await it.settle();
    expect(text()?.value).toBe('mine, and more\n');
    await again('src/a.ts');
    expect(text()?.value).toBe('mine, and more\n');
    it.stage().answer('files.read', () => ({ text: kept, stamp: `of ${kept}` }));
    await it.press('Save');
    await it.press('Open what is on the server');
    await it.until(() => text()?.value === 'by an agent\n');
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

  test('typed on in a new window while a save is on its way, the next save goes through', async () => {
    await open();
    await it.press('src/a.ts');
    await it.until(() => text() !== null);
    await it.type('dialog textarea', 'one\n2\n');
    const answer = Promise.withResolvers<void>();
    const saves = it.asked('files.write').length;
    it.stage().answer('files.write', async ({ text: next, stamp }) => {
      if (stamp !== `of ${kept}`) {
        throw it.stage().refuse({ code: 'changed', message: 'The file has changed meanwhile.' });
      }
      await answer.promise;
      kept = next;
      return { stamp: `of ${kept}` };
    });
    await it.press('Save');
    await again('src/a.ts');
    await it.type('dialog textarea', 'one\n2\n3\n');
    await it.key('dialog textarea', 's', { ctrlKey: true });
    expect(it.asked('files.write').length - saves).toBe(1); // it waits for the one before
    answer.resolve();
    await it.until(() => it.asked('files.read').length > 1);
    await it.settle();
    expect([kept, text()?.value]).toEqual(['one\r\n2\r\n', 'one\n2\n3\n']);
    await it.press('Save');
    await it.until(() => it.text('dialog').includes('Saved'));
    expect(kept).toBe('one\r\n2\r\n3\r\n');
  });

  test('what was read before a save and comes after it is not what the server has', async () => {
    await leave('mine\n');
    const late = Promise.withResolvers<void>();
    it.stage().answer('files.read', async () => {
      const [then, stamp] = [kept, `of ${kept}`];
      await late.promise;
      return { text: then, stamp };
    });
    await again('src/a.ts');
    await it.press('Save');
    await it.until(() => it.text('dialog').includes('Saved'));
    late.resolve();
    await it.settle();
    expect(text()?.value).toBe('mine\n');
    await it.type('dialog textarea', 'mine, and more\n');
    await it.press('Save');
    await it.until(() => it.text('dialog').includes('Saved'));
    expect(kept).toBe('mine, and more\r\n');
  });

  test('typed back while a save is on its way, that is what stands there', async () => {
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
    await it.type('dialog textarea', 'one\ntwo\n');
    answer.resolve();
    await it.until(() => it.text('dialog').includes('Not saved') && kept === 'one\r\n2\r\n');
    await it.settle();
    expect(text()?.value).toBe('one\ntwo\n');
    await it.press('Save');
    await it.until(() => it.text('dialog').includes('Saved'));
    expect(kept).toBe('one\r\ntwo\r\n');
  });

  test('a git that gives up is told over the tree, which is there all the same', async () => {
    await it.until(() => it.stage().deck.session('home/9') !== undefined);
    serve();
    it.stage().answer('files.changed', () => {
      throw it.stage().refuse({ code: 'box_failed', message: 'git could not say it.' });
    });
    await it.press('Files');
    await it.until(() => it.text('dialog').includes('README.md'));
    expect(it.text('dialog')).toMatch(/Changed.*git could not say it\..*README\.md/);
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
