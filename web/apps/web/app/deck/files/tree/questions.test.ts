// What is asked before something of a server goes for good, and what is done when it is another
// thing by the time somebody has answered.
import { afterEach, expect, test } from '@ultimat3/testing';
import { type Driver, describeStage } from '../../../../test/stage';
import { type Element, ID, treeGlobals, treePage } from '../../../../test/tree-page';

const questions = (it: Driver): void => {
  const {
    server,
    rows,
    row,
    names,
    focused,
    key,
    menu,
    choose,
    stateOf,
    isGone,
    last,
    open,
    path,
    again,
    asks,
    leave,
  } = treePage(it);
  afterEach(leave);

  test('Delete asks with how much goes and whether it comes back, and leaves the keys to the next row', async () => {
    await open();
    server.files.set('src/new.ts', 'new');
    it.stage().nav.close();
    await it.settle();
    const box = it.stage().deck.session(ID)?.box ?? '';
    it.stage().nav.open({ name: 'files', box, of: ID, dir: server.root });
    await it.until(() => rows().length > 3);
    const question = (): string => it.page().all('dialog').at(-1)?.textContent ?? '';
    await key('src', 'Delete');
    await it.until(() => question().includes('A folder with 4 files,'));
    // What git ignores is in no list: nobody can say that all of a folder comes back.
    expect(question()).toContain('not counting what git ignores');
    expect(question()).toContain('The rest is gone for good.');
    await it.press('Keep');
    await key('notes.txt', 'Delete');
    await it.until(() => question().includes('so you can bring it back.'));
    await it.press('Keep');
    await key('docs', 'Delete');
    await it.until(() => it.button('Delete docs') !== undefined);
    await it.press('Delete docs');
    await it.until(() => isGone('docs'));
    expect(last('files.delete')).toEqual({ box, path: path('docs'), kind: 'dir' });
    expect(focused()).toBe('lib');
    // Refused, the question stays and says why.
    server.refuse('files.delete');
    await key('notes.txt', 'Delete');
    await it.until(() => it.button('Delete notes.txt') !== undefined);
    await it.press('Delete notes.txt');
    await it.until(() => question().includes('files.delete was refused.'));
    await it.press('Keep');
    expect(names()).toContain('notes.txt');
  });

  test('whoever had the keys before a question has them again, and may write that down at once', async () => {
    await open();
    /** A browser gives the focus back within `close()`, to whoever hears of it there and then. */
    const givesBack = (to: Element): void => {
      const dialog = it.page().all('dialog').at(-1) as unknown as { close(): void };
      const { close } = dialog;
      dialog.close = () => {
        close.call(dialog);
        (to as unknown as HTMLElement).focus();
        it.page().fire(to as never, 'focus', { target: to, currentTarget: to });
      };
    };
    await key('lib', 'Delete');
    await it.until(() => it.button('Delete lib') !== undefined);
    givesBack(row('lib'));
    await it.press('Keep');
    expect([focused(), row('lib').getAttribute('tabindex')]).toEqual(['lib', '0']);
    // The field that finds a file opens its list as soon as it has them.
    await key('lib', 'Delete');
    await it.until(() => it.button('Delete lib') !== undefined);
    givesBack(it.page().find('dialog input') as never);
    await it.press('Keep');
    expect(focused()).toBe('lib');
  });

  test('only what somebody was asked about is rolled back: written again since, they are asked again', async () => {
    // Git is asked every four seconds: here that is when the test says so.
    const { setTimeout: own } = globalThis;
    let poll = (): void => {};
    globalThis.setTimeout = ((run: () => void, ms?: number) => {
      if (ms !== 4000) return own(run, ms);
      poll = run;
      return own(() => {}, 0);
    }) as typeof setTimeout;
    using _ = {
      [Symbol.dispose]: () => {
        globalThis.setTimeout = own;
      },
    };
    await open();
    server.files.set('notes.txt', 'an edit');
    await again();
    await it.until(() => stateOf('notes.txt') === 'changed');
    await menu('notes.txt');
    await choose('Roll back');
    await it.until(() => asks().includes('Roll back notes.txt?'));
    expect(asks()).not.toContain('in the meantime');
    server.files.set('notes.txt', 'an hour of work');
    // The page hears of it while the question is open. What was asked about is still the one before.
    await Bun.sleep(50);
    const before = it.asked('files.changed').length;
    poll();
    await it.until(() => it.asked('files.changed').length > before);
    await it.settle();
    await it.press('Roll back');
    await it.until(() => asks().includes('changed in the meantime'));
    expect(asks()).toContain('Roll back notes.txt?');
    expect(server.files.get('notes.txt')).toBe('an hour of work');
    // Left, nothing is done; the row has the keys.
    await it.press('Keep');
    expect([asks(), focused(), server.files.get('notes.txt')]).toEqual([
      ...['', 'notes.txt', 'an hour of work'],
    ]);
    await menu('notes.txt');
    await choose('Roll back');
    await it.until(() => asks() !== '');
    expect(asks()).not.toContain('in the meantime');
    await it.press('Roll back');
    await it.until(() => server.files.get('notes.txt') === 'notes');
    const [first, second] = it.asked('files.restore').slice(-2) as { readonly seen: number }[];
    expect((second?.seen ?? 0) > (first?.seen ?? 0)).toBe(true);
  });

  test('a file that is back by itself is not written over by the one press that brings it back', async () => {
    await open();
    server.files.delete('docs/web.md');
    await again();
    await it.press('docs');
    await it.until(() => names().includes(' web.md') && isGone('web.md'));
    await menu('web.md');
    server.files.set('docs/web.md', 'an hour of work');
    await choose('Roll back');
    await it.until(() => asks().includes('changed in the meantime'));
    expect(last('files.restore')).toMatchObject({ seen: null });
    expect(server.files.get('docs/web.md')).toBe('an hour of work');
    await it.press('Keep');
    // As the last commit has it, there is nothing to ask about.
    server.files.delete('docs/web.md');
    await again();
    await it.until(() => names().includes(' web.md') && isGone('web.md'));
    await menu('web.md');
    server.files.set('docs/web.md', server.commit.get('docs/web.md') ?? '');
    await choose('Roll back');
    await it.until(() => it.text('dialog nav').includes('so nothing was done'));
    expect(asks()).toBe('');
  });

  test('a file that is a folder by now is not deleted with all that is in it', async () => {
    await open();
    await key('notes.txt', 'Delete');
    await it.until(() => it.button('Delete notes.txt') !== undefined);
    server.files.delete('notes.txt');
    server.files.set('notes.txt/work', 'an hour of it');
    await it.press('Delete notes.txt');
    await it.until(() => it.text('dialog nav').includes('notes.txt is no longer a file'));
    expect([asks(), last('files.delete')]).toMatchObject(['', { kind: 'file' }]);
    expect(server.files.has('notes.txt/work')).toBe(true);
    await it.until(() => row('notes.txt').getAttribute('aria-expanded') === 'false');
    // Asked anew, it is the folder that is meant.
    await key('notes.txt', 'Delete');
    await it.until(() => asks().includes('A folder with 1 file'));
    server.files.delete('notes.txt/work');
    server.files.set('notes.txt', 'back');
    await it.press('Delete notes.txt');
    await it.until(() => it.text('dialog nav').includes('notes.txt is no longer a folder'));
    expect(server.files.get('notes.txt')).toBe('back');
  });
};

describeStage('shells', questions, { globals: treeGlobals });
