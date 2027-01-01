// The tree of the files window: what git says of it, and that it stays true while others work there.
import { afterEach, expect, test } from '@ultimat3/testing';
import { type Driver, describeStage } from '../../../test/stage';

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
  /** The folders that were asked about. */
  const dirsOf = (call: 'files.list' | 'files.changed'): readonly string[] =>
    it.asked(call).map((input) => (input as { readonly dir: string }).dir);
  const serve = (): void => {
    const dir = it.stage().deck.session('home/9')?.dir ?? '';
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
    it.stage().answer('files.read', () => ({ text: 'one\n', stamp: 'x' }));
    it.stage().answer('files.write', () => ({ stamp: 'x' }));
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
    tab.clear();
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
    expect(seen('old.ts')).toEqual(['gone', 'deleted']);
    expect(it.button('old.ts')?.getAttribute('data-gone')).toBe('true');
    // How many are in a folder that is closed; once it is open one sees them.
    const count = () => it.page().find('dialog [data-inside]')?.getAttribute('data-inside');
    expect(count()).toBe('1');
    await it.press('src');
    await it.until(() => it.button('a.ts') !== undefined);
    expect([seen('a.ts'), count()]).toEqual([['changed', 'changed'], undefined]);
  });

  test('how many lines came and went stands at the end of a file, and what two branches want is told', async () => {
    await open();
    const { dir } = it.stage().deck.session('home/9') ?? {};
    it.stage().answer('files.changed', () => ({
      files: [
        { path: `${dir}/README.md`, name: 'README.md', state: 'changed', added: 12, removed: 3 },
        { path: `${dir}/x.ts`, name: 'x.ts', state: 'changed', isConflict: true },
      ],
      more: true,
    }));
    it.stage().nav.close();
    await it.settle();
    await it.press('Files');
    const lines = () => {
      const counts = it.page().find('dialog [data-added]');
      return [counts?.getAttribute('data-added'), counts?.getAttribute('data-removed')];
    };
    await it.until(() => lines()[0] === '+12');
    expect(lines()[1]).toBe('−3');
    // They are drawn, and no part of the name.
    expect(it.button('README.md')?.textContent).toEndWith('README.md');
    expect(it.button('x.ts')?.getAttribute('data-state')).toBe('conflict');
    expect(it.button('x.ts')?.getAttribute('title')).toBe('in conflict: two branches changed it');
    expect(it.text('dialog')).toContain('More files changed than are coloured here.');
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
      const files = [{ path: `${other}/b.ts`, name: 'b.ts', state: 'new' } as const];
      return { files: asked === other ? files : [], more: false };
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
    const reads = () => dirsOf('files.list').filter((each) => each === other).length;
    const once = reads();
    late.resolve();
    await it.until(() => it.button('b.ts')?.getAttribute('data-state') === 'new');
    expect(it.button('other')?.getAttribute('data-state')).toBe('new');
    expect(reads()).toBe(once);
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
    const isGoneThere = () => it.button('old.ts')?.getAttribute('data-gone') === 'true';
    expect(isGoneThere()).toBe(false);
    await it.press('a.ts');
    await it.until(() => it.button('Edit') !== undefined);
    await it.press('Edit');
    await it.type('dialog textarea', 'mine\n');
    const before = it.asked('files.changed').length;
    isGone = true;
    await it.press('Save');
    await it.until(isGoneThere);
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
      const here = asked.endsWith('/lost') ? ['b.ts'] : now;
      return {
        dir: asked,
        entries: (asked === dir ? ['src'] : here).map((name) => ({ name, kind, size: 1 }) as const),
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
    await it.until(() => reads() - before === 2);
    expect(it.button('old.ts')?.getAttribute('data-gone')).toBe('true');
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
    await it.until(() => it.button('b.ts')?.getAttribute('data-gone') === 'true');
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
};

describeStage('shells', files, { globals });
