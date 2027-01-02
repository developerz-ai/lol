// The files of a folder, as somebody uses them: from a terminal, to a file, and back.
import { afterAll, afterEach, beforeAll, expect, test } from '@ultimat3/testing';
import { fakeField } from '../../../test/fake-field';
import { type Driver, describeStage } from '../../../test/stage';
import { draftOf, hasDrafts, keepDraft } from './drafts';
import { readText, writtenAs } from './line-ends';

test('what is shown is saved with the ends its lines had, and one with both is only read', () => {
  for (const text of ['', 'a', 'a\nb\n', 'a\r\nb\r\n', '\ufeffa\r\n', '\ufeff']) {
    const { ends, ...shown } = readText(text);
    if (ends === null) expect.unreachable(`no ends in ${JSON.stringify(text)}`);
    expect(shown.text).not.toMatch(/[\r\ufeff]/);
    expect(writtenAs({ ...shown, ends })).toBe(text);
  }
  // Only the first one is a mark.
  expect(readText('\ufeff\ufeffa').text).toBe('\ufeffa');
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

/** What this tab keeps: emptied after each test, or the window comes back as the last one left it. */
const tab = new Map<string, string>();
const sessionStorage = {
  getItem: (key: string) => tab.get(key) ?? null,
  setItem: (key: string, value: string) => void tab.set(key, value),
};

const globals = {
  sessionStorage,
  getComputedStyle: () => ({ lineHeight: '20px', getPropertyValue: () => '' }),
};

const files = (it: Driver): void => {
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
              { name: 'notes.txt', kind: 'file', size: 1 },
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
  /** What a file says while it is only read. */
  const code = (): string => it.page().find('dialog pre')?.textContent ?? '';
  /** By way of the tree. */
  const pick = async (): Promise<void> => {
    await it.press('src');
    await it.until(() => it.button('a.ts') !== undefined);
    await it.press('a.ts');
  };
  const change = async (): Promise<void> => {
    await pick();
    await it.until(() => it.button('Edit') !== undefined);
    await it.press('Edit');
    await it.until(() => text() !== null);
  };
  const open = async (): Promise<void> => {
    await it.until(() => it.stage().deck.session('home/9') !== undefined);
    serve();
    await it.press('Files');
    await it.until(() => it.text('dialog').includes('notes.txt'));
  };
  let takeAway = (): void => {};
  beforeAll(() => {
    takeAway = fakeField(it, () => true);
  });
  afterAll(() => takeAway());
  afterEach(async () => {
    it.stage().nav.close();
    await it.settle();
    tab.clear();
    it.media.clear();
  });

  test('what is not saved is listed from its first letter on, until it is saved', async () => {
    await open();
    await change();
    const listed = () => it.button(`${it.stage().deck.session('home/9')?.dir}/src/a.ts`);
    expect(listed()).toBeUndefined();
    await it.type('dialog textarea', 'mine\n');
    expect(listed()).toBeDefined();
    await it.press('Save');
    await it.until(() => listed() === undefined);
  });

  test('a file is there to be read, in colours, and is changed only when somebody asks', async () => {
    await open();
    kept = 'const a = 1;\n';
    await pick();
    await it.until(() => code() !== '');
    expect([code(), text(), it.button('Save')]).toEqual(['const a = 1;\n', null, undefined]);
    // Two parts of a page with one name are no help to whoever goes by them.
    const parts = it.page().all('dialog section');
    const called = parts.map((each) => each.getAttribute('aria-label'));
    expect([called.length, new Set(called).size]).toEqual([2, 2]);
    const [part] = it.page().all('dialog pre [data-n]');
    expect(part?.getAttribute('data-n')).toBe('1\n2');
    const coloured = it.page().all('dialog pre [data-n] > span > span');
    expect(coloured.map((each) => each.textContent)).toEqual(['const', '1']);
    await it.press('Edit');
    await it.until(() => text()?.value === kept);
    await it.type('dialog textarea', 'const b = 2;\n');
    await it.press('Read');
    expect([code(), text()?.getAttribute('hidden')]).toEqual(['const b = 2;\n', '']);
    expect(it.text('dialog')).toContain('Not saved');
    await it.press('Save');
    await it.until(() => it.text('dialog').includes('Saved'));
    expect(kept).toBe('const b = 2;\n');
  });

  test('what is typed at the very top comes after the mark the file begins with', async () => {
    await open();
    kept = '\ufeffone\r\ntwo\r\n';
    await change();
    expect((text() as { value: string } | null)?.value).toBe('one\ntwo\n');
    await it.type('dialog textarea', 'using x;\none\ntwo\n');
    await it.press('Save');
    await it.until(() => it.text('dialog').includes('Saved'));
    expect(kept).toBe('\ufeffusing x;\r\none\r\ntwo\r\n');
    // And the next one, which begins with what this one has written.
    await it.type('dialog textarea', 'one\n');
    await it.press('Save');
    await it.until(() => kept === '\ufeffone\r\n');
  });

  test('a small change is saved with the ends of its lines, and Ctrl+S does it', async () => {
    await open();
    await change();
    expect(text()?.value).toBe('one\ntwo\n');
    expect(it.button('Save')).toBeUndefined();
    await it.type('dialog textarea', 'one\n2\n');
    expect(it.text('dialog')).toContain('Not saved');
    await it.key('dialog [data-file]', 's', { ctrlKey: true });
    await it.until(() => it.text('dialog').includes('Saved'));
    expect(kept).toBe('one\r\n2\r\n');
    await it.type('dialog textarea', 'one\n3\n');
    await it.press('Save');
    expect(kept).toBe('one\r\n3\r\n');
  });

  test('closed without a save the text is there again, also when the file is another by then', async () => {
    await open();
    await change();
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
    await change();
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
    expect(it.text('dialog')).toContain('More files changed than');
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

  test('with the tree beside it a text that is thrown away leaves no empty tab', async () => {
    it.media.add('(min-width: 48rem)');
    await leave('mine\n');
    gone();
    it.stage().answer('files.changed', () => ({ files: [], more: false }));
    // Its tab is still in front, so the list over the tree has no need to name it.
    await it.press('Files');
    await it.until(() => text() !== null);
    expect(it.text('dialog nav')).not.toContain('Not saved');
    const tabs = () =>
      it
        .page()
        .all('dialog [role="tab"]')
        .filter((tab) => tab.getAttribute('title')?.startsWith('/')).length;
    expect(tabs()).toBe(1);
    await it.until(() => it.button('Throw my text away') !== undefined);
    await it.press('Throw my text away');
    expect([tabs(), text()]).toEqual([0, null]);
  });

  test('what was typed can be written although the file has two kinds of ends by now', async () => {
    await leave('mine\n');
    kept = 'a\r\nb\n';
    await again('src/a.ts');
    await it.until(() => it.asked('files.read').length > 1);
    expect(text()?.value).toBe('mine\n');
    await it.press('Save');
    await it.press('Open what is on the server');
    await it.until(() => text()?.getAttribute('hidden') === '' && code() === 'a\nb\n');
  });

  test('typed back to what the server has, the next change is one of that', async () => {
    await leave('mine\n');
    kept = 'by an agent\n';
    await again('src/a.ts');
    await it.until(() => it.asked('files.read').length > 1);
    await it.settle();
    await it.type('dialog textarea', 'by an agent\n');
    expect(it.button('Save')).toBeUndefined();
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
    await change();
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
    await it.key('dialog [data-file]', 's', { ctrlKey: true });
    expect(it.asked('files.write').length - saves).toBe(1); // it waits for the one before
    answer.resolve();
    // And then it comes by itself.
    await it.until(() => it.text('dialog').includes('Saved'));
    expect([kept, text()?.value]).toEqual(['one\r\n2\r\n3\r\n', 'one\n2\n3\n']);
    expect(it.asked('files.write').length - saves).toBe(2);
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
    await change();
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
    await it.until(() => it.text('dialog').includes('notes.txt'));
    expect(it.text('dialog')).toMatch(/git could not say it\..*notes\.txt/);
  });

  test('what cannot be read says why, and one with two kinds of ends cannot be written', async () => {
    await open();
    it.stage().answer('files.read', () => {
      throw it.stage().refuse({ code: 'not_allowed', message: 'You may not read it.' });
    });
    await it.press('notes.txt');
    await it.until(() => it.text('dialog').includes('You may not read it.'));
    expect(text()).toBeNull();
    it.stage().answer('files.read', () => ({ text: 'a\r\nb\n', stamp: 'x' }));
    await pick();
    await it.until(() => code() === 'a\nb\n');
    expect([it.button('Edit'), it.button('Save')]).toEqual([undefined, undefined]);
  });
};

describeStage('shells', files, { globals });
