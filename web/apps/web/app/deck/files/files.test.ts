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
  /** What a file says while it is only read. */
  const code = (): string => it.page().find('dialog pre')?.textContent ?? '';
  /** The folders that were asked about. */
  const dirsOf = (call: 'files.list' | 'files.changed'): readonly string[] =>
    it.asked(call).map((input) => (input as { readonly dir: string }).dir);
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
    await it.until(() => it.text('dialog').includes('README.md'));
  };
  afterEach(async () => {
    it.stage().nav.close();
    await it.settle();
  });

  test('from the folder of the terminal: a tree, folder by folder', async () => {
    await open();
    const { box, dir } = it.stage().deck.session('home/9') ?? {};
    expect(it.asked('files.list')).toEqual([{ box, dir }]);
    expect(it.text('dialog')).toMatch(/src.*README\.md/);
    expect(it.text('dialog')).not.toContain('.git');
    await it.press('src');
    await it.until(() => it.asked('files.list').length === 2);
    expect(it.asked('files.list').at(-1)).toEqual({ box, dir: `${dir}/src` });
    expect(it.button('a.ts')).toBeDefined();
  });

  test('git’s colours: a file has its own, a folder that of all that is in it, and no more words', async () => {
    await open();
    const seen = (name: string) =>
      ['data-state', 'title'].map((each) => it.button(name)?.getAttribute(each) ?? '');
    await it.until(() => seen('src')[0] === 'changed');
    expect([seen('src'), seen('README.md')]).toEqual([
      ['changed', '1 changed'],
      ['', ''],
    ]);
    expect(it.text('dialog')).not.toMatch(/changed/i);
    // Gone, so it is only seen.
    expect(seen('old.ts')).toEqual(['gone', 'gone']);
    expect(it.button('old.ts')?.hasAttribute('disabled')).toBe(true);
    await it.press('src');
    await it.until(() => it.button('a.ts') !== undefined);
    expect(seen('a.ts')).toEqual(['changed', 'changed']);
  });

  test('each repository in the tree is asked for its own changes, and an open folder stays open', async () => {
    await open();
    const { box, dir = '' } = it.stage().deck.session('home/9') ?? {};
    const other = `${dir}/other`;
    it.stage().answer('files.list', ({ dir: asked }) => ({
      dir: asked,
      entries:
        asked === dir
          ? [{ name: 'other', kind: 'dir', size: 1 }]
          : ['.git', 'b.ts'].map((name) => ({ name, kind: 'file', size: 1 }) as const),
      more: false,
    }));
    const late = Promise.withResolvers<void>();
    it.stage().answer('files.changed', async ({ dir: asked }) => {
      await late.promise;
      const name = asked === other ? 'b.ts' : 'none.ts';
      return { files: [{ path: `${asked}/${name}`, name, state: 'new' }], more: false };
    });
    it.stage().nav.close();
    await it.settle();
    const before = it.asked('files.changed').length;
    await it.press('Files');
    await it.until(() => it.button('other') !== undefined);
    await it.press('other');
    await it.until(() => it.button('b.ts') !== undefined);
    expect(it.asked('files.changed').slice(before)).toEqual([
      { box, dir },
      { box, dir: other },
    ]);
    const lists = it.asked('files.list').length;
    late.resolve();
    await it.until(() => it.button('b.ts')?.getAttribute('data-state') === 'new');
    expect(it.button('other')?.getAttribute('data-state')).toBe('new');
    expect(it.asked('files.list')).toHaveLength(lists);
  });

  test('gone since its folder was read, it is no more a way to a file; a save asks its own repository alone', async () => {
    const { box, dir = '' } = it.stage().deck.session('home/9') ?? {};
    let isGone = false;
    const file = (name: string) => ({ name, kind: 'file', size: 1 }) as const;
    serve();
    it.stage().answer('files.list', ({ dir: asked }) => ({
      dir: asked,
      entries:
        asked === dir
          ? ['one', 'two'].map((name) => ({ name, kind: 'dir', size: 1 }) as const)
          : ['.git', 'a.ts', ...(isGone ? [] : ['old.ts'])].map(file),
      more: false,
    }));
    it.stage().answer('files.changed', ({ dir: asked }) => ({
      files: isGone ? [{ path: `${asked}/old.ts`, name: 'old.ts', state: 'gone' }] : [],
      more: false,
    }));
    await it.press('Files');
    await it.until(() => it.button('one') !== undefined);
    await it.press('two');
    await it.until(() => it.button('a.ts') !== undefined);
    await it.press('two');
    await it.press('one');
    await it.until(() => it.button('old.ts') !== undefined);
    expect(it.button('old.ts')?.hasAttribute('disabled')).toBe(false);
    await it.press('a.ts');
    await it.until(() => it.button('Edit') !== undefined);
    await it.press('Edit');
    await it.type('dialog textarea', 'mine\n');
    const before = it.asked('files.changed').length;
    isGone = true;
    await it.press('Save');
    await it.until(() => it.button('old.ts')?.hasAttribute('disabled') === true);
    expect(it.asked('files.changed').slice(before)).toEqual([
      { box, dir },
      { box, dir: `${dir}/one` },
    ]);
  });

  test('git and a list that disagree: the folder is read once more, whichever came first', async () => {
    const { dir = '' } = it.stage().deck.session('home/9') ?? {};
    const reads = () => dirsOf('files.list').filter((each) => each === `${dir}/src`).length;
    serve();
    let names = ['a.ts', 'old.ts'];
    let state: 'gone' | 'new' = 'gone';
    const first = Promise.withResolvers<void>();
    it.stage().answer('files.list', async ({ dir: asked }) => {
      const now = names; // as it is when it is asked for
      if (asked !== dir) await first.promise;
      const kind = asked === dir ? 'dir' : 'file';
      return {
        dir: asked,
        entries: (asked === dir ? ['src'] : now).map((name) => ({ name, kind, size: 1 }) as const),
        more: false,
      };
    });
    it.stage().answer('files.changed', () => ({
      files: ['src/old.ts', 'lost/b.ts'].map((name) => ({ path: `${dir}/${name}`, name, state })),
      more: false,
    }));
    await it.press('Files');
    await it.until(() => it.button('src')?.getAttribute('data-state') === 'changed');
    const before = reads();
    await it.press('src');
    names = ['a.ts'];
    first.resolve();
    await it.until(() => it.button('old.ts')?.hasAttribute('disabled') === true);
    expect(reads() - before).toBe(2);
    // One that git forgot but that is there is no reason to read for ever.
    names = ['a.ts', 'old.ts'];
    await it.press('a.ts');
    await it.until(() => it.button('Edit') !== undefined);
    await it.press('Edit');
    await it.type('dialog textarea', 'mine\n');
    await it.press('Save');
    await it.until(() => it.text('dialog').includes('Saved'));
    await it.settle();
    expect(reads() - before).toBeLessThan(4);
    // A folder that comes back is read.
    await it.press('lost');
    await it.until(() => it.button('b.ts')?.hasAttribute('disabled') === true);
    const lost = () => dirsOf('files.list').filter((each) => each === `${dir}/lost`);
    expect(lost()).toEqual([]);
    state = 'new';
    await it.type('dialog textarea', 'mine too\n');
    await it.press('Save');
    await it.until(() => lost().length > 0);
    expect(lost()).toEqual([`${dir}/lost`]);
  });

  test('a save through a link asks the repository of the file that it leads to', async () => {
    const { dir = '' } = it.stage().deck.session('home/9') ?? {};
    serve();
    it.stage().answer('files.list', ({ dir: asked }) => ({
      dir: asked,
      entries:
        asked === dir
          ? ['one', 'two'].map((name) => ({ name, kind: 'dir', size: 1 }) as const)
          : ['.git', 'a.ts'].map((name) => ({ name, kind: 'file', size: 1 }) as const),
      more: false,
    }));
    it.stage().answer('files.write', ({ stamp }) => ({ stamp, path: `${dir}/two/real.ts` }));
    await it.press('Files');
    await it.until(() => it.button('two') !== undefined);
    await it.press('two');
    await it.until(() => it.button('a.ts') !== undefined);
    await it.press('two');
    await it.press('one');
    await it.until(() => it.button('a.ts') !== undefined);
    await it.press('a.ts');
    await it.until(() => it.button('Edit') !== undefined);
    await it.press('Edit');
    await it.type('dialog textarea', 'mine\n');
    const before = it.asked('files.changed').length;
    await it.press('Save');
    await it.until(() => it.text('dialog').includes('Saved'));
    const asked = dirsOf('files.changed').slice(before);
    expect(asked).toEqual([dir, `${dir}/two`, `${dir}/one`]);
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
    const [part] = it.page().all('dialog pre [data-n]');
    expect(part?.getAttribute('data-n')).toBe('1\n2');
    const coloured = it.page().all('dialog pre [data-n] > span > span');
    expect(coloured.map((each) => each.textContent)).toEqual(['const', '1']);
    await it.press('Edit');
    await it.until(() => text()?.value === kept);
    await it.type('dialog textarea', 'const b = 2;\n');
    await it.press('Read');
    expect([code(), text()]).toEqual(['const b = 2;\n', null]);
    expect(it.text('dialog')).toContain('Not saved');
    await it.press('Save');
    await it.until(() => it.text('dialog').includes('Saved'));
    expect(kept).toBe('const b = 2;\n');
  });

  test('a small change is saved with the ends of its lines, and Ctrl+S does it', async () => {
    await open();
    await change();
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
    expect(it.text('dialog')).toContain('More has changed here');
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
    expect(text()?.value).toBe('mine\n');
    await it.press('Save');
    await it.press('Open what is on the server');
    await it.until(() => text() === null && code() === 'a\nb\n');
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
    await it.until(() => it.text('dialog').includes('README.md'));
    expect(it.text('dialog')).toMatch(/git could not say it\..*README\.md/);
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
    await pick();
    await it.until(() => code() === 'a\nb\n');
    expect([it.button('Edit'), it.button('Save')]).toEqual([undefined, undefined]);
  });
});
